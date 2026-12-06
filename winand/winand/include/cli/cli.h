#pragma once

// WinAnd CLI: C++20, header-only command-line engine.
//
// A command handler's function parameters are its parameter schema. Groups
// recursively promote descriptors shared by every executable descendant.
// Promotion affects group help and which shared options can appear before a
// subcommand; it never rewrites the handler signature or positional ordering.

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <sstream>
#include <climits>
#include <limits>
#include <locale>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <thread>
#include <utility>
#include <unordered_map>
#include <vector>
#include "json.h"
#ifndef _WIN32
#include <unistd.h>
#include <sys/ioctl.h>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace winand::cli {

class Output;

// ============================================================================
// Compile-time strings, lists, and policies
// ============================================================================

template<std::size_t N>
struct FixedString {
	char value[N]{};

	constexpr FixedString() = default;

	consteval FixedString(const char (&text)[N]) {
		for (std::size_t i = 0; i < N; ++i) {
			value[i] = text[i];
		}
	}

	[[nodiscard]] constexpr std::string_view view() const noexcept {
		return { value, N - 1 };
	}

	template<std::size_t M>
	constexpr bool operator==(const FixedString<M>& other) const noexcept {
		return view() == other.view();
	}
};

template<FixedString... Values>
struct Names {};

// Command/group names use one ordered list: the first entry is canonical and
// all following entries are aliases. `names<...>` packs that ordered list into
// a FixedString NTTP, so both Command<"name", ...> and
// Command<names<"name", "alias">, ...> use the same template parameter type.
template<FixedString First, FixedString... Rest>
consteval auto make_name_spec() {
	static_assert(!First.view().empty() && ((!Rest.view().empty()) && ...),
		"Command/group names and aliases cannot be empty.");
	static_assert([] {
		for (const char character : First.view()) if (character == '\0') return false;
		return (([&] {
			for (const char character : Rest.view()) if (character == '\0') return false;
			return true;
		}()) && ...);
	}(), "Command/group names and aliases cannot contain embedded null characters.");
	constexpr std::size_t size = First.view().size() +
		(Rest.view().size() + ... + 0) + sizeof...(Rest) + 1;
	FixedString<size> result{};
	std::size_t offset = 0;
	auto append = [&](std::string_view value) {
		for (const char character : value) {
			result.value[offset++] = character;
		}
	};
	append(First.view());
	((result.value[offset++] = '\0', append(Rest.view())), ...);
	return result;
}

template<FixedString First, FixedString... Rest>
inline constexpr auto names = make_name_spec<First, Rest...>();

struct CompletionContext {
	std::string_view command_path;
	std::string_view parameter;
	std::string_view prefix;
	std::string_view insertion_prefix;
	std::span<const std::string_view> arguments;
};

template<auto Provider>
struct CompleteWith {
	static constexpr auto value = Provider;
};

template<class... Ts>
struct TypeList {};

template<class List>
struct CountCompletionPolicies;

struct Required {};
struct Optional {};
struct AfterSubcommand {};
struct AfterSeparator {};
struct Local {};
struct Repeatable {};

template<class Group>
struct OneOfGroup {};

template<FixedString Text>
struct Description {};

template<FixedString Key, FixedString Fallback>
struct LocalizedDescription {
	static constexpr auto key = Key;
	static constexpr auto fallback = Fallback;
};

template<auto Minimum, auto Maximum>
struct Range {};

template<auto... Values>
struct OneOf {};

template<std::size_t Minimum>
struct MinLength {};

template<std::size_t Maximum>
struct MaxLength {};

struct Exists {};
struct File {};
struct Directory {};

template<FixedString... Values>
using StringChoices = OneOf<Values...>;

template<auto Value>
struct DefaultValue {};

template<auto Predicate, FixedString Message = "value failed validation">
struct Validate {};

template<FixedString Key>
struct LocalizedHelp {
	static constexpr auto key = Key;
};

template<class Policy>
struct CommandHelpInfo {
	static constexpr bool localized = false;
	static constexpr std::string_view key{};
};

template<FixedString Key>
struct CommandHelpInfo<LocalizedHelp<Key>> {
	static constexpr bool localized = true;
	static constexpr std::string_view key = Key.view();
};

// ============================================================================
// Parameter descriptors
// ============================================================================

template<class T, class NameSet, class... Policies>
struct Option {
	using value_type = T;
	using names = NameSet;
	using policies = TypeList<Policies...>;
	static_assert(CountCompletionPolicies<policies>::value <= 1,
		"An option can declare at most one CompleteWith provider.");

	T value{};
	bool specified{};
};

template<class NameSet, class... Policies>
struct Flag {
	using value_type = bool;
	using names = NameSet;
	using policies = TypeList<Policies...>;
	static_assert(CountCompletionPolicies<policies>::value == 0,
		"A flag does not consume a value and cannot declare CompleteWith.");

	bool value{};
	std::uint32_t occurrences{};

	[[nodiscard]] constexpr explicit operator bool() const noexcept {
		return value;
	}
};

template<class T, FixedString Name, class... Policies>
struct Positional {
	using value_type = T;
	using policies = TypeList<Policies...>;
	static constexpr auto name = Name;
	static_assert(CountCompletionPolicies<policies>::value <= 1,
		"A positional can declare at most one CompleteWith provider.");

	T value{};
};

template<class T, FixedString Name, class... Policies>
struct Rest {
	using value_type = T;
	using policies = TypeList<Policies...>;
	static constexpr auto name = Name;
	static_assert(CountCompletionPolicies<policies>::value <= 1,
		"A Rest parameter can declare at most one CompleteWith provider.");

	std::vector<T> value{};
};

template<class T>
struct IsStdVector : std::false_type {};

template<class T, class Allocator>
struct IsStdVector<std::vector<T, Allocator>> : std::true_type {
	using value_type = T;
};

template<class T>
inline constexpr bool is_std_vector_v = IsStdVector<std::remove_cvref_t<T>>::value;

template<class T>
struct IsStdOptional : std::false_type {};

template<class T>
struct IsStdOptional<std::optional<T>> : std::true_type {
	using value_type = T;
};

template<class T>
inline constexpr bool is_std_optional_v = IsStdOptional<std::remove_cvref_t<T>>::value;

// ============================================================================
// Type-list operations
// ============================================================================

template<class T, class List>
struct Contains;

template<class T, class... Ts>
struct Contains<T, TypeList<Ts...>> : std::bool_constant<(std::is_same_v<T, Ts> || ...)> {};

template<class T, class List>
inline constexpr bool contains_v = Contains<T, List>::value;

template<class T, class List>
struct PushFront;

template<class T, class... Ts>
struct PushFront<T, TypeList<Ts...>> {
	using type = TypeList<T, Ts...>;
};

template<class... Lists>
struct Concat;

template<>
struct Concat<> {
	using type = TypeList<>;
};

template<class... Ts>
struct Concat<TypeList<Ts...>> {
	using type = TypeList<Ts...>;
};

template<class... A, class... B, class... Rest>
struct Concat<TypeList<A...>, TypeList<B...>, Rest...> {
	using type = typename Concat<TypeList<A..., B...>, Rest...>::type;
};

template<class List, class T>
struct AppendUnique;

template<class... Ts, class T>
struct AppendUnique<TypeList<Ts...>, T> {
	using type = std::conditional_t<contains_v<T, TypeList<Ts...>>,
		TypeList<Ts...>, TypeList<Ts..., T>>;
};

template<class Source, class Destination = TypeList<>>
struct UniqueAppendAll;

template<class Destination>
struct UniqueAppendAll<TypeList<>, Destination> {
	using type = Destination;
};

template<class Head, class... Tail, class Destination>
struct UniqueAppendAll<TypeList<Head, Tail...>, Destination> {
	using next = typename AppendUnique<Destination, Head>::type;
	using type = typename UniqueAppendAll<TypeList<Tail...>, next>::type;
};

template<class... Lists>
struct ConcatUnique;

template<>
struct ConcatUnique<> {
	using type = TypeList<>;
};

template<class List>
struct ConcatUnique<List> {
	using type = typename UniqueAppendAll<List>::type;
};

template<class First, class Second, class... Rest>
struct ConcatUnique<First, Second, Rest...> {
	using merged = typename UniqueAppendAll<Second, typename UniqueAppendAll<First>::type>::type;
	using type = typename ConcatUnique<merged, Rest...>::type;
};

template<class List, template<class> class Predicate>
struct Filter;

template<template<class> class Predicate>
struct Filter<TypeList<>, Predicate> {
	using type = TypeList<>;
};

template<class Head, class... Tail, template<class> class Predicate>
struct Filter<TypeList<Head, Tail...>, Predicate> {
private:
	using filtered_tail = typename Filter<TypeList<Tail...>, Predicate>::type;

public:
	using type = std::conditional_t<Predicate<Head>::value,
		typename PushFront<Head, filtered_tail>::type, filtered_tail>;
};

template<class Candidates, class Set>
struct Intersection;

template<class Set>
struct Intersection<TypeList<>, Set> {
	using type = TypeList<>;
};

template<class Head, class... Tail, class Set>
struct Intersection<TypeList<Head, Tail...>, Set> {
private:
	using intersected_tail = typename Intersection<TypeList<Tail...>, Set>::type;

public:
	using type = std::conditional_t<contains_v<Head, Set>,
		typename PushFront<Head, intersected_tail>::type, intersected_tail>;
};

// ============================================================================
// Descriptor traits and policies
// ============================================================================

enum class ParameterKind {
	option,
	flag,
	positional,
	rest
};

template<class T>
struct ParameterInfo;

template<class T, class NameSet, class... Policies>
struct ParameterInfo<Option<T, NameSet, Policies...>> {
	static constexpr ParameterKind kind = ParameterKind::option;
	static constexpr bool promotable = !contains_v<Local, TypeList<Policies...>>;
	static constexpr bool before_subcommand = !contains_v<AfterSubcommand, TypeList<Policies...>>;
};

template<class NameSet, class... Policies>
struct ParameterInfo<Flag<NameSet, Policies...>> {
	static constexpr ParameterKind kind = ParameterKind::flag;
	static constexpr bool promotable = !contains_v<Local, TypeList<Policies...>>;
	static constexpr bool before_subcommand = !contains_v<AfterSubcommand, TypeList<Policies...>>;
};

template<class T, FixedString Name, class... Policies>
struct ParameterInfo<Positional<T, Name, Policies...>> {
	static constexpr ParameterKind kind = ParameterKind::positional;
	static constexpr bool promotable = !contains_v<Local, TypeList<Policies...>>;
	static constexpr bool before_subcommand = false;
};

template<class T, FixedString Name, class... Policies>
struct ParameterInfo<Rest<T, Name, Policies...>> {
	static constexpr ParameterKind kind = ParameterKind::rest;
	static constexpr bool promotable = !contains_v<Local, TypeList<Policies...>>;
	static constexpr bool before_subcommand = false;
};

template<class T>
inline constexpr bool is_option_v = ParameterInfo<T>::kind == ParameterKind::option;

template<class T>
inline constexpr bool is_flag_v = ParameterInfo<T>::kind == ParameterKind::flag;

template<class T>
inline constexpr bool is_positional_v = ParameterInfo<T>::kind == ParameterKind::positional;

template<class T>
inline constexpr bool is_rest_v = ParameterInfo<T>::kind == ParameterKind::rest;

template<class T>
inline constexpr bool is_named_parameter_v = is_option_v<T> || is_flag_v<T>;

template<class T>
struct IsPromotable : std::bool_constant<ParameterInfo<T>::promotable> {};

template<class T>
struct IsBeforeSubcommand : std::bool_constant<
	is_named_parameter_v<T> && ParameterInfo<T>::before_subcommand> {};

template<class List>
using PromotableParameters = typename Filter<List, IsPromotable>::type;

template<class List>
using BeforeSubcommandParameters = typename Filter<List, IsBeforeSubcommand>::type;

template<class T>
struct PolicyList;

template<class T, class NameSet, class... Policies>
struct PolicyList<Option<T, NameSet, Policies...>> {
	using type = TypeList<Policies...>;
};

template<class NameSet, class... Policies>
struct PolicyList<Flag<NameSet, Policies...>> {
	using type = TypeList<Policies...>;
};

template<class T, FixedString Name, class... Policies>
struct PolicyList<Positional<T, Name, Policies...>> {
	using type = TypeList<Policies...>;
};

template<class T, FixedString Name, class... Policies>
struct PolicyList<Rest<T, Name, Policies...>> {
	using type = TypeList<Policies...>;
};

template<class Policy>
struct IsCompletionPolicy : std::false_type {};

template<auto Provider>
struct IsCompletionPolicy<CompleteWith<Provider>> : std::true_type {};

template<class List>
struct CountCompletionPolicies;

template<class... Policies>
struct CountCompletionPolicies<TypeList<Policies...>>
	: std::integral_constant<std::size_t, (std::size_t{0} + ... + IsCompletionPolicy<Policies>::value)> {};

template<class PolicyListType>
struct DynamicCompletionPolicy;

template<>
struct DynamicCompletionPolicy<TypeList<>> {
	static bool append(
		const CompletionContext&,
		std::vector<std::string>&) {
		return false;
	}
};

template<class Head, class... Tail>
struct DynamicCompletionPolicy<TypeList<Head, Tail...>> {
	static bool append(
		const CompletionContext& context,
		std::vector<std::string>& output) {
		if constexpr (IsCompletionPolicy<Head>::value) {
			using provider = Head;
			auto items = std::invoke(provider::value, context);
			for (const auto& item : items) {
				if (item.starts_with(context.prefix)) {
					output.emplace_back(std::string(context.insertion_prefix) + item);
				}
			}
			return true;
		} else {
			return DynamicCompletionPolicy<TypeList<Tail...>>::append(context, output);
		}
	}
};

template<class Policy, class List>
struct HasPolicy;

template<class Policy, class... Policies>
struct HasPolicy<Policy, TypeList<Policies...>>
	: std::bool_constant<(std::is_same_v<Policy, Policies> || ...)> {};

template<class Policy, class Parameter>
inline constexpr bool has_policy_v = HasPolicy<Policy, typename PolicyList<Parameter>::type>::value;

template<class Policy>
struct DefaultPolicy {
	static constexpr bool exists = false;
};

template<auto Value>
struct DefaultPolicy<DefaultValue<Value>> {
	static constexpr bool exists = true;
	static constexpr auto value = Value;
};

template<class List>
struct FindDefault;

template<>
struct FindDefault<TypeList<>> {
	static constexpr bool exists = false;
};

template<class Head, class... Tail>
struct FindDefault<TypeList<Head, Tail...>> {
private:
	using tail = FindDefault<TypeList<Tail...>>;

public:
	static constexpr bool exists = DefaultPolicy<Head>::exists || tail::exists;

	static constexpr auto get() requires (exists) {
		if constexpr (DefaultPolicy<Head>::exists) {
			return DefaultPolicy<Head>::value;
		} else {
			return tail::get();
		}
	}
};

template<class Parameter>
inline constexpr bool has_default_v = FindDefault<typename PolicyList<Parameter>::type>::exists;

template<class Policy>
struct OneOfGroupInfo {
	static constexpr bool exists = false;
	using type = void;
};

template<class Group>
struct OneOfGroupInfo<OneOfGroup<Group>> {
	static constexpr bool exists = true;
	using type = Group;
};

template<class Policies>
struct FindOneOfGroup;

template<>
struct FindOneOfGroup<TypeList<>> {
	static constexpr bool exists = false;
	using type = void;
};

template<class Head, class... Tail>
struct FindOneOfGroup<TypeList<Head, Tail...>> {
private:
	using tail = FindOneOfGroup<TypeList<Tail...>>;

public:
	static constexpr bool exists = OneOfGroupInfo<Head>::exists || tail::exists;
	using type = std::conditional_t<OneOfGroupInfo<Head>::exists,
		typename OneOfGroupInfo<Head>::type, typename tail::type>;
};

template<class Parameter>
using ParameterOneOfGroup = FindOneOfGroup<typename PolicyList<Parameter>::type>;

template<class Left, class Right>
inline constexpr bool shares_one_of_group_v = ParameterOneOfGroup<Left>::exists &&
	ParameterOneOfGroup<Right>::exists &&
	std::is_same_v<typename ParameterOneOfGroup<Left>::type,
		typename ParameterOneOfGroup<Right>::type>;

template<class Parameter>
inline constexpr bool is_repeatable_v = is_std_vector_v<typename Parameter::value_type> ||
	has_policy_v<Repeatable, Parameter>;

template<class Parameter>
inline constexpr bool is_required_v = has_policy_v<Required, Parameter> ||
	(is_positional_v<Parameter> && !has_policy_v<Optional, Parameter> && !has_default_v<Parameter>);

// ============================================================================
// Function traits and command tree
// ============================================================================

template<class T>
struct FunctionTraits : FunctionTraits<decltype(&T::operator())> {};

template<class C, class R, class... Args>
struct FunctionTraits<R(C::*)(Args...) const> {
	using result_type = R;
	using arguments = TypeList<std::remove_cvref_t<Args>...>;
};

template<class C, class R, class... Args>
struct FunctionTraits<R(C::*)(Args...) const noexcept> : FunctionTraits<R(C::*)(Args...) const> {};

template<class C, class R, class... Args>
struct FunctionTraits<R(C::*)(Args...)> {
	using result_type = R;
	using arguments = TypeList<std::remove_cvref_t<Args>...>;
};

template<class C, class R, class... Args>
struct FunctionTraits<R(C::*)(Args...) noexcept> : FunctionTraits<R(C::*)(Args...)> {};

template<class R, class... Args>
struct FunctionTraits<R(*)(Args...)> {
	using result_type = R;
	using arguments = TypeList<std::remove_cvref_t<Args>...>;
};

template<class R, class... Args>
struct FunctionTraits<R(*)(Args...) noexcept> : FunctionTraits<R(*)(Args...)> {};

template<class Parameter>
struct ParameterNames {
	using type = Names<>;
};

template<class T, class NameSet, class... Policies>
struct ParameterNames<Option<T, NameSet, Policies...>> {
	using type = NameSet;
};

template<class NameSet, class... Policies>
struct ParameterNames<Flag<NameSet, Policies...>> {
	using type = NameSet;
};

template<FixedString Value, class NameSet>
struct ContainsFixedString;

template<FixedString Value, FixedString... Existing>
struct ContainsFixedString<Value, Names<Existing...>>
	: std::bool_constant<((Value == Existing) || ...)> {};

template<class A, class B>
struct NamesOverlap;

template<FixedString... A, FixedString... B>
struct NamesOverlap<Names<A...>, Names<B...>>
	: std::bool_constant<(ContainsFixedString<A, Names<B...>>::value || ...)> {};

template<class A, class B>
inline constexpr bool names_overlap_v = NamesOverlap<
	typename ParameterNames<A>::type,
	typename ParameterNames<B>::type>::value;

template<class A, class B>
struct PositionalNameOverlap : std::false_type {};

template<class A, FixedString NameA, class... PoliciesA,
	class B, FixedString NameB, class... PoliciesB>
struct PositionalNameOverlap<Positional<A, NameA, PoliciesA...>, Positional<B, NameB, PoliciesB...>>
	: std::bool_constant<NameA == NameB> {};

template<class A, FixedString NameA, class... PoliciesA,
	class B, FixedString NameB, class... PoliciesB>
struct PositionalNameOverlap<Positional<A, NameA, PoliciesA...>, Rest<B, NameB, PoliciesB...>>
	: std::bool_constant<NameA == NameB> {};

template<class A, FixedString NameA, class... PoliciesA,
	class B, FixedString NameB, class... PoliciesB>
struct PositionalNameOverlap<Rest<A, NameA, PoliciesA...>, Positional<B, NameB, PoliciesB...>>
	: std::bool_constant<NameA == NameB> {};

template<class A, FixedString NameA, class... PoliciesA,
	class B, FixedString NameB, class... PoliciesB>
struct PositionalNameOverlap<Rest<A, NameA, PoliciesA...>, Rest<B, NameB, PoliciesB...>>
	: std::bool_constant<NameA == NameB> {};

template<class... Parameters>
struct UniqueParameterNames;

template<>
struct UniqueParameterNames<> : std::true_type {};

template<class Head, class... Tail>
struct UniqueParameterNames<Head, Tail...>
	: std::bool_constant<
		((!names_overlap_v<Head, Tail> && !PositionalNameOverlap<Head, Tail>::value) && ...) &&
		UniqueParameterNames<Tail...>::value> {};

template<class List>
struct UniqueParameterNamesInList;

template<class... Parameters>
struct UniqueParameterNamesInList<TypeList<Parameters...>> : UniqueParameterNames<Parameters...> {};

template<FixedString NameSpec>
consteval auto canonical_command_name() {
	constexpr std::size_t length = [] {
		std::size_t result = 0;
		while (result < sizeof(NameSpec.value) - 1 && NameSpec.value[result] != '\0') {
			++result;
		}
		return result;
	}();
	constexpr auto text = NameSpec.view();
	FixedString<length + 1> result{};
	for (std::size_t index = 0; index < length; ++index) {
		result.value[index] = text[index];
	}
	return result;
}

template<FixedString NameSpec>
consteval bool valid_command_name_spec() {
	const auto text = NameSpec.view();
	std::size_t start = 0;
	std::size_t count = 0;
	while (start < text.size()) {
		const auto end = text.find('\0', start);
		const auto length = end == std::string_view::npos ? text.size() - start : end - start;
		const auto name = text.substr(start, length);
		if (name.empty() || name.front() == '-') {
			return false;
		}
		for (const char character : name) {
			if (character <= ' ') {
				return false;
			}
		}
		++count;
		if (end == std::string_view::npos) {
			break;
		}
		start = end + 1;
	}
	if (count == 0) {
		return false;
	}
	// Reject duplicate canonical/alias spellings.
	start = 0;
	while (start < text.size()) {
		const auto first_end = text.find('\0', start);
		const auto first_length = first_end == std::string_view::npos ? text.size() - start : first_end - start;
		const auto first = text.substr(start, first_length);
		std::size_t next = first_end == std::string_view::npos ? text.size() : first_end + 1;
		while (next < text.size()) {
			const auto next_end = text.find('\0', next);
			const auto next_length = next_end == std::string_view::npos ? text.size() - next : next_end - next;
			if (first == text.substr(next, next_length)) {
				return false;
			}
			if (next_end == std::string_view::npos) {
				break;
			}
			next = next_end + 1;
		}
		if (first_end == std::string_view::npos) {
			break;
		}
		start = first_end + 1;
	}
	return true;
}

template<FixedString NameSpec>
constexpr bool command_name_matches(std::string_view value) noexcept {
	const auto text = NameSpec.view();
	std::size_t start = 0;
	while (start < text.size()) {
		const auto end = text.find('\0', start);
		const auto length = end == std::string_view::npos ? text.size() - start : end - start;
		if (text.substr(start, length) == value) {
			return true;
		}
		if (end == std::string_view::npos) {
			break;
		}
		start = end + 1;
	}
	return false;
}

template<FixedString NameSpec>
void append_command_aliases(std::vector<std::string>& values) {
	const auto text = NameSpec.view();
	std::size_t start = 0;
	const auto first_end = text.find('\0');
	if (first_end == std::string_view::npos) {
		return;
	}
	start = first_end + 1;
	while (start < text.size()) {
		const auto end = text.find('\0', start);
		const auto length = end == std::string_view::npos ? text.size() - start : end - start;
		values.emplace_back(text.substr(start, length));
		if (end == std::string_view::npos) {
			break;
		}
		start = end + 1;
	}
}

template<class A, class B>
struct CommandNamesOverlap : std::bool_constant<
	command_name_matches<A::name_spec>(B::name.view()) ||
	command_name_matches<B::name_spec>(A::name.view()) ||
	[] {
		const auto a = A::name_spec.view();
		std::size_t start = 0;
		while (start < a.size()) {
			const auto end = a.find('\0', start);
			const auto length = end == std::string_view::npos ? a.size() - start : end - start;
			if (command_name_matches<B::name_spec>(a.substr(start, length))) {
				return true;
			}
			if (end == std::string_view::npos) break;
			start = end + 1;
		}
		return false;
	}()> {}; 

template<class... Children>
struct UniqueChildNames;

template<>
struct UniqueChildNames<> : std::true_type {};

template<class Head, class... Tail>
struct UniqueChildNames<Head, Tail...>
	: std::bool_constant<
		((!CommandNamesOverlap<Head, Tail>::value) && ...) &&
		UniqueChildNames<Tail...>::value> {};

template<class Parameter>
struct ValidParameterNames : std::true_type {};

template<FixedString Value>
consteval bool valid_option_alias() {
	const auto text = Value.view();
	if (text == "--" || text.size() < 2 || text.front() != '-') {
		return false;
	}
	for (const char character : text) {
		if (character <= ' ' || character == '=') {
			return false;
		}
	}
	if (text.starts_with("--")) {
		return text.size() > 2 && text[2] != '-';
	}
	// A single-dash alias is exactly one short-option character. This keeps
	// -abc unambiguous as a bundle of -a, -b, and -c.
	return text.size() == 2 && text[1] != '-';
}

template<FixedString... Values>
struct UniqueAliasValues : std::true_type {};

template<FixedString First, FixedString... Rest>
struct UniqueAliasValues<First, Rest...>
	: std::bool_constant<((!(First == Rest)) && ...) && UniqueAliasValues<Rest...>::value> {};

template<class NameSet>
struct ValidNameSet;

template<FixedString... Values>
struct ValidNameSet<Names<Values...>> : std::bool_constant<
	(sizeof...(Values) > 0) &&
	(valid_option_alias<Values>() && ...) &&
	UniqueAliasValues<Values...>::value> {};

template<class T, class NameSet, class... Policies>
struct ValidParameterNames<Option<T, NameSet, Policies...>> : ValidNameSet<NameSet> {};

template<class NameSet, class... Policies>
struct ValidParameterNames<Flag<NameSet, Policies...>> : ValidNameSet<NameSet> {};

template<class List>
struct ValidParameterList;

template<>
struct ValidParameterList<TypeList<>> : std::true_type {};

template<class Head, class... Tail>
struct ValidParameterList<TypeList<Head, Tail...>>
	: std::bool_constant<ValidParameterNames<Head>::value && ValidParameterList<TypeList<Tail...>>::value> {};

template<class List, bool RestSeen = false>
struct ValidRestLayout;

template<bool RestSeen>
struct ValidRestLayout<TypeList<>, RestSeen> : std::true_type {};

template<class Head, class... Tail, bool RestSeen>
struct ValidRestLayout<TypeList<Head, Tail...>, RestSeen>
	: std::bool_constant<
		!(RestSeen && (is_positional_v<Head> || is_rest_v<Head>)) &&
		ValidRestLayout<TypeList<Tail...>, RestSeen || is_rest_v<Head>>::value> {};

template<FixedString Name>
consteval bool valid_command_name() {
	const auto text = Name.view();
	if (text.empty() || text.front() == '-') {
		return false;
	}
	for (const char character : text) {
		if (character <= ' ') {
			return false;
		}
	}
	return true;
}

template<class List>
struct LastType;

template<class T>
struct LastType<TypeList<T>> { using type = T; };

template<class Head, class... Tail>
struct LastType<TypeList<Head, Tail...>> : LastType<TypeList<Tail...>> {};

template<class List>
struct PopBack;

template<class T>
struct PopBack<TypeList<T>> { using type = TypeList<>; };

template<class Head, class... Tail>
struct PopBack<TypeList<Head, Tail...>> {
	using type = typename PushFront<Head, typename PopBack<TypeList<Tail...>>::type>::type;
};

template<class T>
struct IsOutputArgument : std::bool_constant<std::is_same_v<T, Output>> {};

template<class List>
struct CountOutputArguments;

template<class... Args>
struct CountOutputArguments<TypeList<Args...>>
	: std::integral_constant<std::size_t, (std::size_t{0} + ... + IsOutputArgument<Args>::value)> {};

template<class List, bool Empty = std::is_same_v<List, TypeList<>>>
struct StripOutputArgument;

template<class List>
struct StripOutputArgument<List, true> {
	using type = TypeList<>;
	static constexpr bool has_output = false;
};

template<class... Args>
struct StripOutputArgument<TypeList<Args...>, false> {
	using last = typename LastType<TypeList<Args...>>::type;
	static constexpr bool has_output = IsOutputArgument<last>::value;
	static_assert(CountOutputArguments<TypeList<Args...>>::value == (has_output ? 1u : 0u),
		"Output& is an injected runtime parameter and must appear at most once, as the final handler parameter.");
	using type = std::conditional_t<has_output,
		typename PopBack<TypeList<Args...>>::type, TypeList<Args...>>;
};

template<FixedString NameSpec, auto Handler, FixedString Help = "", class HelpPolicy = void>
struct Command {
	static constexpr auto name_spec = NameSpec;
	static constexpr auto name = canonical_command_name<NameSpec>();
	static constexpr auto help = Help;
	using help_policy = HelpPolicy;
	static constexpr auto handler = Handler;

	static_assert(valid_command_name_spec<NameSpec>(), "Command names must be unique, nonempty names without whitespace or a leading '-'.");

	using function_traits = FunctionTraits<decltype(Handler)>;
	using result_type = typename function_traits::result_type;
	using handler_arguments = typename function_traits::arguments;
	using argument_info = StripOutputArgument<handler_arguments>;
	using parameters = typename argument_info::type;
	static constexpr bool accepts_output = argument_info::has_output;
	using promotable_parameters = PromotableParameters<parameters>;
	using before_subcommand_parameters = BeforeSubcommandParameters<promotable_parameters>;

	static_assert(std::is_void_v<result_type> || std::convertible_to<result_type, int>,
		"A command handler must return void or a value convertible to int.");
	static_assert(UniqueParameterNamesInList<parameters>::value,
		"A command cannot declare two parameters with the same option alias.");
	static_assert(ValidParameterList<parameters>::value,
		"Every option and flag must declare at least one valid alias.");
	static_assert(ValidRestLayout<parameters>::value,
		"A Rest parameter must be the final positional parameter in the command signature.");
};
template<class Current, class... Children>
struct IntersectChildren;

template<class Current>
struct IntersectChildren<Current> {
	using type = Current;
};

template<class Current, class Child, class... Rest>
struct IntersectChildren<Current, Child, Rest...> {
	using next = typename Intersection<Current, typename Child::promotable_parameters>::type;
	using type = typename IntersectChildren<next, Rest...>::type;
};

template<class... Children>
struct GroupPromotion;

template<class First, class... Rest>
struct GroupPromotion<First, Rest...> {
	using type = typename IntersectChildren<typename First::promotable_parameters, Rest...>::type;
};

template<FixedString NameSpec, class FirstChild, class... OtherChildren>
struct Group {
	static constexpr auto name_spec = NameSpec;
	static constexpr auto name = canonical_command_name<NameSpec>();
	using children = TypeList<FirstChild, OtherChildren...>;
	using promoted_parameters = typename GroupPromotion<FirstChild, OtherChildren...>::type;
	using promotable_parameters = promoted_parameters;
	using before_subcommand_parameters = BeforeSubcommandParameters<promoted_parameters>;

	static_assert(valid_command_name_spec<NameSpec>(), "Group names must be unique, nonempty names without whitespace or a leading '-'.");
	static_assert(UniqueChildNames<FirstChild, OtherChildren...>::value,
		"A group cannot contain children with duplicate canonical names or aliases.");
};

template<class T>
struct IsGroup : std::false_type {};

template<FixedString NameSpec, class FirstChild, class... OtherChildren>
struct IsGroup<Group<NameSpec, FirstChild, OtherChildren...>> : std::true_type {};

template<class T>
inline constexpr bool is_group_v = IsGroup<T>::value;

template<class GroupType>
struct GroupHelpDescription {
	static constexpr std::string_view value{};
};

// ============================================================================
// ValueParser customization point
// ============================================================================

template<class T, class Enable = void>
struct ValueParser {
	static bool parse(std::string_view, T&, std::string& error) {
		error = "no ValueParser<T> specialization exists for this parameter type";
		return false;
	}
};

template<>
struct ValueParser<std::string> {
	static bool parse(std::string_view text, std::string& value, std::string&) {
		value.assign(text);
		return true;
	}
};

template<class T>
struct ValueParser<std::optional<T>> {
	static bool parse(std::string_view text, std::optional<T>& value, std::string& error) {
		T parsed{};
		if (!ValueParser<T>::parse(text, parsed, error)) {
			return false;
		}
		value = std::move(parsed);
		return true;
	}
};

template<class T, class Allocator>
struct ValueParser<std::vector<T, Allocator>> {
	static bool parse(std::string_view text, std::vector<T, Allocator>& value, std::string& error) {
		T parsed{};
		if (!ValueParser<T>::parse(text, parsed, error)) {
			return false;
		}
		value.push_back(std::move(parsed));
		return true;
	}
};

template<>
struct ValueParser<std::filesystem::path> {
	static bool parse(std::string_view text, std::filesystem::path& value, std::string&) {
		std::u8string utf8;
		utf8.reserve(text.size());
		for (const char character : text) {
			utf8.push_back(static_cast<char8_t>(character));
		}
		value = std::filesystem::path(utf8);
		return true;
	}
};

template<>
struct ValueParser<bool> {
	static bool parse(std::string_view text, bool& value, std::string& error) {
		if (text == "true" || text == "1" || text == "yes" || text == "on") {
			value = true;
			return true;
		}
		if (text == "false" || text == "0" || text == "no" || text == "off") {
			value = false;
			return true;
		}
		error = "expected true/false, yes/no, on/off, or 1/0";
		return false;
	}
};

template<std::integral T>
	requires (!std::is_same_v<T, bool>)
struct ValueParser<T> {
	static bool parse(std::string_view text, T& value, std::string& error) {
		T parsed{};
		const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
		if (ec != std::errc{} || end != text.data() + text.size()) {
			error = "expected an integer";
			return false;
		}
		value = parsed;
		return true;
	}
};

template<std::floating_point T>
struct ValueParser<T> {
	static bool parse(std::string_view text, T& value, std::string& error) {
		T parsed{};
		const auto [end, ec] = std::from_chars(
			text.data(), text.data() + text.size(), parsed, std::chars_format::general);
		if (ec != std::errc{} || end != text.data() + text.size()) {
			error = "expected a number";
			return false;
		}
		value = parsed;
		return true;
	}
};

// ============================================================================
// Localization
// ============================================================================

// Catalogs use UTF-8 keys and UTF-8 text. Message identifiers are stable API
// identifiers; displayed text is never used as a lookup key.
enum class PluralCategory : unsigned char {
	zero,
	one,
	two,
	few,
	many,
	other
};

struct FormatArgument {
	std::string name;
	std::string value;
};

inline FormatArgument Arg(std::string_view name, std::string_view value) {
	return { std::string(name), std::string(value) };
}

inline FormatArgument Arg(std::string_view name, const std::string& value) {
	return { std::string(name), value };
}

inline FormatArgument Arg(std::string_view name, const char* value) {
	return { std::string(name), value ? std::string(value) : std::string{} };
}

inline FormatArgument Arg(std::string_view name, std::wstring_view value) {
	return { std::string(name), winand::encode_text(value, winand::Encoding::Utf8) };
}

inline FormatArgument Arg(std::string_view name, const std::wstring& value) {
	return Arg(name, std::wstring_view(value));
}

inline FormatArgument Arg(std::string_view name, bool value) {
	return { std::string(name), value ? "true" : "false" };
}

template<std::integral T>
	requires (!std::same_as<std::remove_cv_t<T>, bool>)
FormatArgument Arg(std::string_view name, T value) {
	return { std::string(name), std::to_string(value) };
}

template<std::floating_point T>
FormatArgument Arg(std::string_view name, T value) {
	std::ostringstream stream;
	stream << value;
	return { std::string(name), stream.str() };
}

template<FixedString Key, FixedString Text>
struct Translation {
	static constexpr auto key = Key;
	static constexpr auto text = Text;
};

class Localization;

inline PluralCategory FrenchPluralRule(std::uint64_t count) noexcept;

class Localization {
public:
	using PluralRule = PluralCategory(*)(std::uint64_t) noexcept;
	using LocaleProvider = std::string(*)();

	Localization() : state_(std::make_shared<State>()) {
		state_->plural_rules.emplace("fr", &FrenchPluralRule);
		state_->plural_rules.emplace("ru", &RussianPluralRule);
		state_->plural_rules.emplace("uk", &RussianPluralRule);
		state_->plural_rules.emplace("ar", &ArabicPluralRule);
		state_->plural_rules.emplace("bn", &EnglishPluralRule);

		// The built-in English catalog is the guaranteed fallback catalog.
		auto& english = state_->catalogs["en-US"];
		english.emplace("cli.required", "required");
		english.emplace("cli.help.before_or_after_subcommand", "before or after subcommand");
		english.emplace("cli.help.after_subcommand", "after subcommand");
		english.emplace("cli.help.selected_command_position", "supplied in the selected command's argument position");
		english.emplace("cli.help.usage", "Usage");
		english.emplace("cli.help.shared_parameters", "shared parameters");
		english.emplace("cli.help.command", "command");
		english.emplace("cli.help.arguments", "arguments");
		english.emplace("cli.help.shared_parameters_heading", "Shared parameters");
		english.emplace("cli.help.commands", "Commands");
		english.emplace("cli.help.parameters", "Parameters");
		english.emplace("cli.help.global_options", "Global options");
		english.emplace("cli.help.options", "Options");
		english.emplace("cli.help.show_help", "Show this help message");
		english.emplace("cli.option.help", "Show this help message");
		english.emplace("cli.option.verbose", "Increase output verbosity; repeat for debug output");
		english.emplace("cli.option.quiet", "Suppress status and warning messages");
		english.emplace("cli.option.no_color", "Disable colored output");
		english.emplace("cli.option.output", "Select output format with --format: auto, text, json, or jsonl");
		english.emplace("cli.option.color", "Color policy: auto, always, or never");
		english.emplace("cli.option.interactive", "Interactive rendering: auto, always, or never");
		english.emplace("cli.option.locale", "Select a language or locale, such as en or bn-BD");
		english.emplace("cli.option.version", "Show version information");
		english.emplace("cli.diagnostic.verbose", "verbose");
		english.emplace("cli.diagnostic.warning", "warning");
		english.emplace("cli.diagnostic.error", "error");
		english.emplace("cli.diagnostic.debug", "debug");

		state_->system_locale = NormalizeLocale(DetectSystemLocale());
		state_->locale = state_->system_locale;
	}

	// The selected locale is an explicit override. Passing an empty locale
	// resets it to the operating-system preference.
	void SetLocale(std::string_view locale) const {
		std::scoped_lock lock(state_->mutex);
		if (locale.empty()) {
			state_->locale_explicit = false;
			state_->locale = state_->system_locale;
			return;
		}
		state_->locale = NormalizeLocale(locale);
		state_->locale_explicit = true;
	}

	void ResetLocale() const {
		SetLocale({});
	}

	// Providers are per Localization instance, so tests and embedding apps can
	// override OS locale detection without changing process-global state.
	void SetSystemLocaleProvider(LocaleProvider provider) const {
		const auto detected = NormalizeLocale(provider ? provider() : DetectSystemLocale());
		std::scoped_lock lock(state_->mutex);
		state_->locale_provider = provider;
		state_->system_locale = detected;
		if (!state_->locale_explicit) state_->locale = state_->system_locale;
	}

	void RefreshSystemLocale() const {
		LocaleProvider provider{};
		{
			std::scoped_lock lock(state_->mutex);
			provider = state_->locale_provider;
		}
		const auto detected = NormalizeLocale(provider ? provider() : DetectSystemLocale());
		std::scoped_lock lock(state_->mutex);
		state_->system_locale = detected;
		if (!state_->locale_explicit) state_->locale = state_->system_locale;
	}

	void SetFallbackLocale(std::string_view locale) const {
		std::scoped_lock lock(state_->mutex);
		state_->fallback_locale = locale.empty() ? "en-US" : NormalizeLocale(locale);
	}

	// Locale() reports the effective locale after checking registered catalogs.
	// RequestedLocale() retains the OS/requested locale for diagnostics/settings.
	[[nodiscard]] std::string Locale() const {
		std::scoped_lock lock(state_->mutex);
		return EffectiveLocaleLocked(*state_);
	}

	[[nodiscard]] std::string RequestedLocale() const {
		std::scoped_lock lock(state_->mutex);
		return state_->locale;
	}

	[[nodiscard]] std::string SystemLocale() const {
		std::scoped_lock lock(state_->mutex);
		return state_->system_locale;
	}

	[[nodiscard]] std::string FallbackLocale() const {
		std::scoped_lock lock(state_->mutex);
		return state_->fallback_locale;
	}

	[[nodiscard]] bool HasCatalog(std::string_view locale) const {
		std::scoped_lock lock(state_->mutex);
		std::string normalized;
		if (!TryNormalizeLocale(locale, normalized)) return false;
		return HasCatalogInChainLocked(*state_, normalized);
	}

	[[nodiscard]] std::vector<std::string> AvailableLocales() const {
		std::scoped_lock lock(state_->mutex);
		std::vector<std::string> result;
		result.reserve(state_->catalogs.size());
		for (const auto& [locale, ignored] : state_->catalogs) {
			(void)ignored;
			result.push_back(locale);
		}
		return result;
	}

	// Re-registering a key replaces the previous value. Application catalogs
	// can therefore intentionally override package and built-in translations.
	void Add(std::string_view locale, std::string_view key, std::string_view text) const {
		std::string normalized;
		if (key.empty() || !TryNormalizeLocale(locale, normalized)) return;
		std::scoped_lock lock(state_->mutex);
		state_->catalogs[normalized].insert_or_assign(std::string(key), std::string(text));
	}

	void AddCatalog(std::string_view locale,
		const std::map<std::string, std::string, std::less<>>& entries) const {
		std::string normalized;
		if (!TryNormalizeLocale(locale, normalized)) return;
		std::scoped_lock lock(state_->mutex);
		auto& catalog = state_->catalogs[normalized];
		for (const auto& [key, text] : entries) {
			if (!key.empty()) catalog.insert_or_assign(key, text);
		}
	}

	// Runtime catalogs can be supplied as a flat JSON object. Every value must
	// be a string; validation completes before the catalog is mutated.
	[[nodiscard]] bool AddCatalog(std::string_view locale, const winand::Value& value,
		std::string* error = nullptr) const {
		std::string normalized;
		if (!TryNormalizeLocale(locale, normalized)) {
			if (error) *error = "invalid locale identifier";
			return false;
		}
		const auto* object = std::get_if<winand::Value::Object>(&value.data);
		if (!object) {
			if (error) *error = "localization catalog must be a JSON object";
			return false;
		}
		std::map<std::string, std::string, std::less<>> entries;
		for (const auto& [key, item] : *object) {
			const auto* text = std::get_if<std::wstring>(&item.data);
			if (!text) {
				if (error) *error = "every localization catalog value must be a string";
				return false;
			}
			entries.emplace(winand::encode_text(key, winand::Encoding::Utf8),
				winand::encode_text(*text, winand::Encoding::Utf8));
		}
		AddCatalog(normalized, entries);
		return true;
	}

	[[nodiscard]] bool LoadCatalog(std::string_view locale,
		const std::filesystem::path& path, std::string* error = nullptr) const {
		try {
			return AddCatalog(locale, winand::JsonDeserializer::Load(path), error);
		} catch (const std::exception& exception) {
			if (error) *error = exception.what();
			return false;
		} catch (...) {
			if (error) *error = "failed to load localization catalog";
			return false;
		}
	}

	template<class Catalog>
	void Register() const {
		Catalog::Register(*this);
	}

	void RegisterPluralRule(std::string_view locale, PluralRule rule) const {
		std::string normalized;
		if (!rule || !TryNormalizeLocale(locale, normalized)) return;
		std::scoped_lock lock(state_->mutex);
		state_->plural_rules[LanguageOnly(normalized)] = rule;
	}

	[[nodiscard]] std::string Translate(
		std::string_view key,
		std::string_view fallback = {}) const {
		std::scoped_lock lock(state_->mutex);
		for (const auto& locale : FallbackChain(EffectiveLocaleLocked(*state_), state_->fallback_locale)) {
			const auto catalog = state_->catalogs.find(locale);
			if (catalog == state_->catalogs.end()) continue;
			const auto message = catalog->second.find(key);
			if (message != catalog->second.end()) return message->second;
		}
		return fallback.empty() ? std::string(key) : std::string(fallback);
	}

	[[nodiscard]] std::string Format(
		std::string_view key,
		std::span<const FormatArgument> arguments,
		std::string_view fallback = {}) const {
		const auto message = Translate(key, fallback);
		std::string result;
		result.reserve(message.size());
		for (std::size_t index = 0; index < message.size();) {
			if (message[index] == '{' && index + 1 < message.size() && message[index + 1] == '{') {
				result.push_back('{');
				index += 2;
				continue;
			}
			if (message[index] == '}' && index + 1 < message.size() && message[index + 1] == '}') {
				result.push_back('}');
				index += 2;
				continue;
			}
			if (message[index] == '{') {
				const auto close = message.find('}', index + 1);
				if (close != std::string::npos) {
					const std::string_view name(message.data() + index + 1, close - index - 1);
					const auto argument = std::find_if(arguments.begin(), arguments.end(),
						[&](const auto& item) { return item.name == name; });
					if (argument != arguments.end()) result += argument->value;
					else result.append(message, index, close - index + 1);
					index = close + 1;
					continue;
				}
			}
			result.push_back(message[index++]);
		}
		return result;
	}

	[[nodiscard]] std::string Format(
		std::string_view key,
		std::initializer_list<FormatArgument> arguments,
		std::string_view fallback = {}) const {
		return Format(key, std::span<const FormatArgument>(arguments.begin(), arguments.size()), fallback);
	}

	[[nodiscard]] std::string TranslatePlural(
		std::string_view key,
		std::uint64_t count,
		std::span<const FormatArgument> arguments,
		std::string_view fallback = "{count}") const {
		PluralRule rule = &EnglishPluralRule;
		{
			std::scoped_lock lock(state_->mutex);
			const auto locale = EffectiveLocaleLocked(*state_);
			const auto found = state_->plural_rules.find(LanguageOnly(locale));
			if (found != state_->plural_rules.end()) rule = found->second;
		}
		const auto category = PluralSuffix(rule(count));
		std::string category_key(key);
		category_key.push_back('.');
		category_key += category;
		auto message = Translate(category_key, {});
		if (message == category_key && category != "other") {
			const auto other_key = std::string(key) + ".other";
			message = Translate(other_key, fallback);
		}
		if (message == category_key) message = std::string(fallback);
		std::vector<FormatArgument> values(arguments.begin(), arguments.end());
		const auto existing = std::find_if(values.begin(), values.end(),
			[](const auto& item) { return item.name == "count"; });
		if (existing == values.end()) values.push_back(Arg("count", count));
		else existing->value = std::to_string(count);
		return Format(category_key, values, message);
	}

	[[nodiscard]] std::string TranslatePlural(
		std::string_view key,
		std::uint64_t count,
		std::string_view fallback = "{count}") const {
		return TranslatePlural(key, count, std::span<const FormatArgument>{}, fallback);
	}

	[[nodiscard]] static std::string DetectSystemLocale() {
#ifdef _WIN32
		wchar_t locale_name[LOCALE_NAME_MAX_LENGTH]{};
		int length = GetUserDefaultLocaleName(locale_name, LOCALE_NAME_MAX_LENGTH);
		if (length <= 1) length = GetSystemDefaultLocaleName(locale_name, LOCALE_NAME_MAX_LENGTH);
		if (length > 1) {
			return winand::encode_text(
				std::wstring_view(locale_name, static_cast<std::size_t>(length - 1)),
				winand::Encoding::Utf8);
		}
#else
		// POSIX locale precedence: LC_ALL overrides the category-specific
		// LC_MESSAGES, which overrides LANG. Empty variables are ignored.
		for (const char* name : { "LC_ALL", "LC_MESSAGES", "LANG" }) {
			const char* value = std::getenv(name);
			if (!value || !*value) continue;
			return std::string(value);
		}

		// Some hosts expose the configured user locale through the C++ locale
		// facility even when the conventional environment variables are absent.
		try {
			const auto locale = std::locale("").name();
			if (!locale.empty() && locale != "*") return locale;
		} catch (const std::exception&) {
			// A host without a configured locale uses the guaranteed fallback.
		}
#endif
		return "en-US";
	}
private:
	struct State {
		mutable std::mutex mutex;
		std::string locale = "en-US";
		std::string system_locale = "en-US";
		std::string fallback_locale = "en-US";
		bool locale_explicit{};
		LocaleProvider locale_provider{};
		std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>> catalogs;
		std::map<std::string, PluralRule, std::less<>> plural_rules;
	};

	static bool TryNormalizeLocale(std::string_view locale, std::string& result) {
		if (locale.empty()) return false;
		if (const auto separator = locale.find_first_of(".@"); separator != std::string_view::npos)
			locale = locale.substr(0, separator);
		if (locale == "C" || locale == "POSIX" || locale == "c" || locale == "posix") {
			result = "en-US";
			return true;
		}

		result.clear();
		result.reserve(locale.size());
		std::size_t start = 0;
		std::size_t part_index = 0;
		while (start <= locale.size()) {
			const auto end = locale.find_first_of("-_", start);
			const auto part = locale.substr(start,
				end == std::string_view::npos ? locale.size() - start : end - start);
			if (part.empty() || part.size() > 8) return false;
			for (const unsigned char character : part) {
				if (!std::isalnum(character)) return false;
			}
			if (part_index == 0 && (part.size() < 2 || part.size() > 8 ||
				!std::all_of(part.begin(), part.end(), [](unsigned char c) { return std::isalpha(c) != 0; })))
				return false;

			if (part_index != 0) result.push_back('-');
			const bool alphabetic = std::all_of(part.begin(), part.end(),
				[](unsigned char c) { return std::isalpha(c) != 0; });
			for (std::size_t index = 0; index < part.size(); ++index) {
				const auto character = static_cast<unsigned char>(part[index]);
				if (part_index == 1 && alphabetic && part.size() == 4)
					result.push_back(static_cast<char>(index == 0 ? std::toupper(character) : std::tolower(character)));
				else if (part_index > 0 && alphabetic && part.size() == 2)
					result.push_back(static_cast<char>(std::toupper(character)));
				else
					result.push_back(static_cast<char>(std::tolower(character)));
			}
			++part_index;
			if (end == std::string_view::npos) break;
			start = end + 1;
		}
		return part_index != 0;
	}

	static std::string NormalizeLocale(std::string_view locale) {
		std::string result;
		return TryNormalizeLocale(locale, result) ? result : "en-US";
	}

	static std::string LanguageOnly(std::string_view locale) {
		const auto separator = locale.find('-');
		return std::string(locale.substr(0, separator));
	}

	static bool HasCatalogInChainLocked(const State& state, std::string locale) {
		while (!locale.empty()) {
			if (state.catalogs.contains(locale)) return true;
			const auto separator = locale.rfind('-');
			if (separator == std::string::npos) break;
			locale.resize(separator);
		}
		return false;
	}

	static std::string EffectiveLocaleLocked(const State& state) {
		if (HasCatalogInChainLocked(state, state.locale)) return state.locale;
		if (HasCatalogInChainLocked(state, state.fallback_locale)) return state.fallback_locale;
		return "en-US";
	}

	static std::vector<std::string> FallbackChain(std::string locale, std::string fallback) {
		std::vector<std::string> result;
		auto append_chain = [&](std::string value) {
			while (!value.empty()) {
				if (std::find(result.begin(), result.end(), value) == result.end()) result.push_back(value);
				const auto separator = value.rfind('-');
				if (separator == std::string::npos) break;
				value.resize(separator);
			}
		};
		append_chain(std::move(locale));
		append_chain(std::move(fallback));
		// English is the non-removable final fallback, even when an embedding
		// application configures an additional intermediate fallback locale.
		append_chain("en-US");
		return result;
	}

	static PluralCategory EnglishPluralRule(std::uint64_t count) noexcept {
		return count == 1 ? PluralCategory::one : PluralCategory::other;
	}

	static PluralCategory RussianPluralRule(std::uint64_t count) noexcept {
		const auto mod10 = count % 10;
		const auto mod100 = count % 100;
		if (mod10 == 1 && mod100 != 11) return PluralCategory::one;
		if (mod10 >= 2 && mod10 <= 4 && (mod100 < 12 || mod100 > 14)) return PluralCategory::few;
		if (mod10 == 0 || (mod10 >= 5 && mod10 <= 9) || (mod100 >= 11 && mod100 <= 14))
			return PluralCategory::many;
		return PluralCategory::other;
	}

	static PluralCategory ArabicPluralRule(std::uint64_t count) noexcept {
		if (count == 0) return PluralCategory::zero;
		if (count == 1) return PluralCategory::one;
		if (count == 2) return PluralCategory::two;
		const auto mod100 = count % 100;
		if (mod100 >= 3 && mod100 <= 10) return PluralCategory::few;
		if (mod100 >= 11 && mod100 <= 99) return PluralCategory::many;
		return PluralCategory::other;
	}

	static std::string_view PluralSuffix(PluralCategory category) noexcept {
		switch (category) {
		case PluralCategory::zero: return "zero";
		case PluralCategory::one: return "one";
		case PluralCategory::two: return "two";
		case PluralCategory::few: return "few";
		case PluralCategory::many: return "many";
		default: return "other";
		}
	}

	std::shared_ptr<State> state_;
};
inline PluralCategory FrenchPluralRule(std::uint64_t count) noexcept {
	return count <= 1 ? PluralCategory::one : PluralCategory::other;
}

template<FixedString Locale, class... Entries>
struct StaticCatalog {
	static constexpr auto locale = Locale;

	template<class CatalogEntry>
	static void AddEntry(const Localization& localization) {
		localization.Add(Locale.view(), CatalogEntry::key.view(), CatalogEntry::text.view());
	}

	static void Register(const Localization& localization) {
		(AddEntry<Entries>(localization), ...);
	}
};


// ============================================================================
// Built-in presentation models
// ============================================================================

struct KeyValue {
	std::string key;
	std::string value;
};

struct KeyValueList {
	std::vector<KeyValue> entries;
};

struct Table {
	std::string title;
	std::vector<std::string> columns;
	std::vector<std::vector<std::string>> rows;
	bool show_header = true;
};

struct Panel {
	std::string title;
	std::string content;
};

struct Columns {
	std::vector<std::string> items;
	std::size_t gap = 2;
};

struct TreeNode {
	std::string label;
	std::vector<TreeNode> children;
};

enum class TextStyle : unsigned char {
	normal,
	muted,
	emphasis,
	info,
	success,
	warning,
	error
};

// ============================================================================
// Output runtime
// ============================================================================

enum class OutputFormat {
	automatic,
	text,
	json,
	jsonl
};

struct OutputFormatSelection {};
struct VerbositySelection {};
struct ColorSelection {};

enum class ColorMode {
	automatic,
	always,
	never
};

enum class InteractiveMode {
	automatic,
	always,
	never
};

enum class Verbosity : unsigned char {
	quiet,
	normal,
	verbose,
	debug
};

enum class DiagnosticLevel : unsigned char {
	status,
	verbose,
	warning,
	error,
	debug
};

struct OutputOptions {
	OutputFormat format = OutputFormat::automatic;
	ColorMode color = ColorMode::automatic;
	InteractiveMode interactive = InteractiveMode::automatic;
	Verbosity verbosity = Verbosity::normal;
	std::optional<bool> stdout_interactive{};
	std::optional<bool> stderr_interactive{};
	// Zero means detect the current terminal width, falling back to 80 columns.
	std::size_t terminal_width = 0;
	std::string locale{};
	Localization localization{};
};

namespace detail {

struct OutputChunk {
	std::string text;
	bool diagnostic{};
	bool transient{};
	std::uint64_t coalesce_key{};
};

struct OutputState {
	static constexpr std::size_t maximum_queued_chunks = 256;

	std::ostream* standard_output{};
	std::ostream* standard_error{};
	OutputOptions options{};
	Localization localization{};
	mutable std::mutex mutex;
	std::condition_variable completed_condition;
	std::condition_variable write_condition;
	std::condition_variable write_space_condition;
	std::deque<OutputChunk> pending_writes;
	std::thread writer;
	std::size_t active_leases{};
	bool handler_completed{};
	bool finishing{};
	bool finished{};
	bool cancelled{};
	bool writer_stopping{};
	bool writer_active{};
	bool transport_failed{};
	bool record_mode{};
	bool record_open{};
	bool record_first{true};
	bool document_written{};
	int exit_code{};
	std::uint64_t next_progress_id{1};
	std::string progress_label;
	std::optional<std::size_t> progress_total;
	std::size_t progress_value{};
	bool progress_active{};
	bool progress_reported{};

	void StartWriter() {
		writer = std::thread([this] { WriterLoop(); });
	}

	bool Enqueue(std::unique_lock<std::mutex>& lock, OutputChunk chunk) {
		if (cancelled || finished || transport_failed) return false;
		if (chunk.transient) {
			const auto pending = std::find_if(pending_writes.rbegin(), pending_writes.rend(),
				[&](const auto& item) {
					return item.transient && item.coalesce_key == chunk.coalesce_key &&
						item.diagnostic == chunk.diagnostic;
				});
			if (pending != pending_writes.rend()) {
				*pending = std::move(chunk);
				write_condition.notify_one();
				return true;
			}
		}
		write_space_condition.wait(lock, [&] {
			return pending_writes.size() < maximum_queued_chunks || cancelled ||
				finished || transport_failed;
		});
		if (cancelled || finished || transport_failed) return false;
		pending_writes.push_back(std::move(chunk));
		write_condition.notify_one();
		return true;
	}

	void WaitForWrites(std::unique_lock<std::mutex>& lock) {
		completed_condition.wait(lock, [&] {
			return (pending_writes.empty() && !writer_active) || transport_failed || cancelled;
		});
	}

	void WriterLoop() noexcept {
		for (;;) {
			OutputChunk chunk;
			{
				std::unique_lock lock(mutex);
				write_condition.wait(lock, [&] { return writer_stopping || !pending_writes.empty(); });
				if (pending_writes.empty() && writer_stopping) break;
				chunk = std::move(pending_writes.front());
				pending_writes.pop_front();
				writer_active = true;
				write_space_condition.notify_all();
			}

			bool failed = false;
			try {
				auto& stream = chunk.diagnostic ? *standard_error : *standard_output;
				stream.write(chunk.text.data(), static_cast<std::streamsize>(chunk.text.size()));
				stream.flush();
				failed = !stream;
			} catch (...) {
				failed = true;
			}

			{
				std::scoped_lock lock(mutex);
				writer_active = false;
				if (failed) {
					transport_failed = true;
					if (exit_code == 0) exit_code = 1;
					pending_writes.clear();
				}
			}
			write_space_condition.notify_all();
			completed_condition.notify_all();
		}
		completed_condition.notify_all();
	}

	~OutputState() {
		{
			std::scoped_lock lock(mutex);
			writer_stopping = true;
		}
		write_condition.notify_all();
		write_space_condition.notify_all();
		if (writer.joinable()) writer.join();
	}
};

inline bool IsTerminal(std::ostream& stream, bool is_error) noexcept {
	(void)stream;
#ifdef _WIN32
	const DWORD id = is_error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
	const HANDLE handle = GetStdHandle(id);
	DWORD mode{};
	return handle != INVALID_HANDLE_VALUE && handle != nullptr && GetConsoleMode(handle, &mode);
#else
	(void)is_error;
	return ::isatty(is_error ? STDERR_FILENO : STDOUT_FILENO) != 0;
#endif
}

inline bool IsInteractive(const OutputOptions& options, std::ostream& stream, bool is_error) noexcept {
	const auto explicit_value = is_error ? options.stderr_interactive : options.stdout_interactive;
	if (explicit_value) return *explicit_value;
	if (options.interactive == InteractiveMode::always) return true;
	if (options.interactive == InteractiveMode::never) return false;
	return IsTerminal(stream, is_error);
}

inline std::size_t DetectTerminalWidth(bool is_error) noexcept {
#ifdef _WIN32
	const DWORD id = is_error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
	const HANDLE handle = GetStdHandle(id);
	CONSOLE_SCREEN_BUFFER_INFO info{};
	if (handle != INVALID_HANDLE_VALUE && handle != nullptr &&
		GetConsoleScreenBufferInfo(handle, &info)) {
		const auto width = static_cast<int>(info.srWindow.Right) -
			static_cast<int>(info.srWindow.Left) + 1;
		if (width > 0) return static_cast<std::size_t>(width);
	}
#else
	struct winsize size{};
	const int descriptor = is_error ? STDERR_FILENO : STDOUT_FILENO;
	if (::ioctl(descriptor, TIOCGWINSZ, &size) == 0 && size.ws_col > 0)
		return static_cast<std::size_t>(size.ws_col);
#endif
	return 80;
}

inline std::wstring Utf8ToWide(std::string_view text) {
	std::wstring result;
	result.reserve(text.size());
	for (std::size_t index = 0; index < text.size();) {
		const auto first = static_cast<unsigned char>(text[index]);
		std::uint32_t codepoint{};
		std::size_t count{};
		if (first < 0x80) {
			codepoint = first;
			count = 1;
		} else if ((first & 0xE0) == 0xC0) {
			codepoint = first & 0x1F;
			count = 2;
		} else if ((first & 0xF0) == 0xE0) {
			codepoint = first & 0x0F;
			count = 3;
		} else if ((first & 0xF8) == 0xF0) {
			codepoint = first & 0x07;
			count = 4;
		} else {
			result.push_back(static_cast<wchar_t>(0xFFFD));
			++index;
			continue;
		}
		if (index + count > text.size()) {
			result.push_back(static_cast<wchar_t>(0xFFFD));
			break;
		}
		bool valid = true;
		for (std::size_t offset = 1; offset < count; ++offset) {
			const auto next = static_cast<unsigned char>(text[index + offset]);
			if ((next & 0xC0) != 0x80) {
				valid = false;
				break;
			}
			codepoint = (codepoint << 6) | (next & 0x3F);
		}
		const bool overlong = (count == 2 && codepoint < 0x80) ||
			(count == 3 && codepoint < 0x800) ||
			(count == 4 && codepoint < 0x10000);
		if (!valid || overlong || codepoint > 0x10FFFF ||
			(codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
			result.push_back(static_cast<wchar_t>(0xFFFD));
			++index;
			continue;
		}
#if WCHAR_MAX <= 0xFFFF
		if (codepoint > 0xFFFF) {
			codepoint -= 0x10000;
			result.push_back(static_cast<wchar_t>(0xD800 + (codepoint >> 10)));
			result.push_back(static_cast<wchar_t>(0xDC00 + (codepoint & 0x3FF)));
		} else {
			result.push_back(static_cast<wchar_t>(codepoint));
		}
#else
		result.push_back(static_cast<wchar_t>(codepoint));
#endif
		index += count;
	}
	return result;
}

inline std::string WideToUtf8(std::wstring_view text) {
	return winand::encode_text(text, winand::Encoding::Utf8);
}

inline bool IsCombiningCodePoint(std::uint32_t codepoint) noexcept {
	return (codepoint >= 0x0300 && codepoint <= 0x036F) ||
		(codepoint >= 0x0483 && codepoint <= 0x0489) ||
		(codepoint >= 0x0591 && codepoint <= 0x05BD) ||
		codepoint == 0x05BF || (codepoint >= 0x05C1 && codepoint <= 0x05C2) ||
		(codepoint >= 0x0610 && codepoint <= 0x061A) ||
		(codepoint >= 0x064B && codepoint <= 0x065F) || codepoint == 0x0670 ||
		(codepoint >= 0x06D6 && codepoint <= 0x06ED) ||
		(codepoint >= 0x1AB0 && codepoint <= 0x1AFF) ||
		(codepoint >= 0x1DC0 && codepoint <= 0x1DFF) ||
		(codepoint >= 0x20D0 && codepoint <= 0x20FF) ||
		(codepoint >= 0xFE00 && codepoint <= 0xFE0F) ||
		(codepoint >= 0xFE20 && codepoint <= 0xFE2F) ||
		(codepoint >= 0x1F3FB && codepoint <= 0x1F3FF) ||
		(codepoint >= 0xE0100 && codepoint <= 0xE01EF);
}

inline bool IsWideCodePoint(std::uint32_t codepoint) noexcept {
	return codepoint >= 0x1100 && (
		codepoint <= 0x115F || codepoint == 0x2329 || codepoint == 0x232A ||
		(codepoint >= 0x2E80 && codepoint <= 0xA4CF && codepoint != 0x303F) ||
		(codepoint >= 0xAC00 && codepoint <= 0xD7A3) ||
		(codepoint >= 0xF900 && codepoint <= 0xFAFF) ||
		(codepoint >= 0xFE10 && codepoint <= 0xFE19) ||
		(codepoint >= 0xFE30 && codepoint <= 0xFE6F) ||
		(codepoint >= 0xFF00 && codepoint <= 0xFF60) ||
		(codepoint >= 0xFFE0 && codepoint <= 0xFFE6) ||
		(codepoint >= 0x1F300 && codepoint <= 0x1FAFF) ||
		(codepoint >= 0x20000 && codepoint <= 0x3FFFD));
}

inline std::size_t DisplayWidthUtf8(std::string_view text) {
	const auto wide = Utf8ToWide(text);
	std::size_t width = 0;
	bool join_next = false;
	bool regional_indicator_pending = false;
	for (std::size_t index = 0; index < wide.size(); ++index) {
		std::uint32_t codepoint = static_cast<std::uint32_t>(wide[index]);
#if WCHAR_MAX <= 0xFFFF
		if (codepoint >= 0xD800 && codepoint <= 0xDBFF && index + 1 < wide.size()) {
			const auto low = static_cast<std::uint32_t>(wide[index + 1]);
			if (low >= 0xDC00 && low <= 0xDFFF) {
				codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
				++index;
			}
		}
#endif
		if (codepoint == 0x200D) {
			join_next = true;
			continue;
		}
		if (codepoint >= 0x1F1E6 && codepoint <= 0x1F1FF) {
			if (!regional_indicator_pending) width += 2;
			regional_indicator_pending = !regional_indicator_pending;
			join_next = false;
			continue;
		}
		regional_indicator_pending = false;
		if (IsCombiningCodePoint(codepoint) || codepoint < 0x20 ||
			(codepoint >= 0x7F && codepoint < 0xA0)) continue;
		if (join_next) {
			join_next = false;
			continue;
		}
		width += IsWideCodePoint(codepoint) ? 2 : 1;
	}
	return width;
}

inline void AppendIndent(std::string& output, std::size_t depth) {
	output.append(depth * 2, ' ');
}

inline std::string JsonScalarText(const winand::Value& value) {
	return std::visit([](const auto& item) -> std::string {
		using T = std::remove_cvref_t<decltype(item)>;
		if constexpr (std::is_same_v<T, std::nullptr_t>) {
			return "null";
		} else if constexpr (std::is_same_v<T, bool>) {
			return item ? "true" : "false";
		} else if constexpr (std::is_same_v<T, double>) {
			std::ostringstream stream;
			stream << item;
			return stream.str();
		} else if constexpr (std::is_same_v<T, std::wstring>) {
			return WideToUtf8(item);
		} else {
			return {};
		}
	}, value.data);
}

inline std::string FormatValue(const winand::Value& value);
inline std::string RenderObjectArray(const winand::Value::Array& values, std::size_t depth);

inline void RenderValue(const winand::Value& value, std::string& output, std::size_t depth = 0) {
	std::visit([&](const auto& item) {
		using T = std::remove_cvref_t<decltype(item)>;
		if constexpr (std::is_same_v<T, winand::Value::Object>) {
			for (const auto& [key, child] : item) {
				AppendIndent(output, depth);
				output += WideToUtf8(key);
				output += ":";
				if (std::holds_alternative<winand::Value::Object>(child.data) ||
					std::holds_alternative<winand::Value::Array>(child.data)) {
					output += "\n";
					RenderValue(child, output, depth + 1);
				} else {
					output += " ";
					output += JsonScalarText(child);
					output += "\n";
				}
			}
		} else if constexpr (std::is_same_v<T, winand::Value::Array>) {
			const bool object_rows = !item.empty() && std::all_of(item.begin(), item.end(), [](const auto& child) {
				return std::holds_alternative<winand::Value::Object>(child.data);
			});
			if (object_rows) {
				output += RenderObjectArray(item, depth);
			} else {
				for (const auto& child : item) {
					AppendIndent(output, depth);
					output += "- ";
					if (std::holds_alternative<winand::Value::Object>(child.data) ||
						std::holds_alternative<winand::Value::Array>(child.data)) {
						output += "\n";
						RenderValue(child, output, depth + 1);
					} else {
						output += JsonScalarText(child);
						output += "\n";
					}
				}
			}
		} else {
			output += JsonScalarText(value);
			output += "\n";
		}
	}, value.data);
}

inline std::string FormatValue(const winand::Value& value) {
	std::string result;
	RenderValue(value, result);
	return result;
}

} // namespace detail

class Output;

template<class T, class Enable = void>
struct ToValue;

template<>
struct ToValue<winand::Value> {
	static winand::Value Convert(const winand::Value& value) { return value; }
};

template<>
struct ToValue<std::nullptr_t> {
	static winand::Value Convert(std::nullptr_t) { return winand::Value{ nullptr }; }
};

template<>
struct ToValue<bool> {
	static winand::Value Convert(bool value) { return winand::Value{ value }; }
};

template<std::integral T>
	requires (!std::same_as<std::remove_cv_t<T>, bool>)
struct ToValue<T> {
	static winand::Value Convert(T value) {
		constexpr std::int64_t exact_limit = 9'007'199'254'740'991LL;
		if constexpr (std::numeric_limits<T>::digits > 53) {
			if constexpr (std::is_signed_v<T>) {
				if (value < -static_cast<T>(exact_limit) || value > static_cast<T>(exact_limit)) {
					return winand::Value{ detail::Utf8ToWide(std::to_string(value)) };
				}
			} else if (value > static_cast<T>(exact_limit)) {
				return winand::Value{ detail::Utf8ToWide(std::to_string(value)) };
			}
		}
		return winand::Value{ static_cast<double>(value) };
	}
};

template<std::floating_point T>
struct ToValue<T> {
	static winand::Value Convert(T value) { return winand::Value{ static_cast<double>(value) }; }
};

template<>
struct ToValue<std::string> {
	static winand::Value Convert(const std::string& value) {
		return winand::Value{ detail::Utf8ToWide(value) };
	}
};

template<>
struct ToValue<std::string_view> {
	static winand::Value Convert(std::string_view value) {
		return winand::Value{ detail::Utf8ToWide(value) };
	}
};

template<std::size_t N>
struct ToValue<char[N]> {
	static winand::Value Convert(const char (&value)[N]) {
		return winand::Value{ detail::Utf8ToWide(std::string_view(value, N - 1)) };
	}
};

template<>
struct ToValue<std::wstring> {
	static winand::Value Convert(const std::wstring& value) { return winand::Value{ value }; }
};

template<>
struct ToValue<std::wstring_view> {
	static winand::Value Convert(std::wstring_view value) { return winand::Value{ std::wstring(value) }; }
};

template<>
struct ToValue<std::filesystem::path> {
	static winand::Value Convert(const std::filesystem::path& value) {
#if defined(_WIN32)
		return winand::Value{ value.native() };
#else
		const auto text = value.u8string();
		return winand::Value{ detail::Utf8ToWide(std::string_view(
			reinterpret_cast<const char*>(text.data()), text.size())) };
#endif
	}
};

template<class T>
struct ToValue<std::optional<T>> {
	static winand::Value Convert(const std::optional<T>& value) {
		return value ? ToValue<T>::Convert(*value) : winand::Value{ nullptr };
	}
};

template<class T, class Allocator>
struct ToValue<std::vector<T, Allocator>> {
	static winand::Value Convert(const std::vector<T, Allocator>& values) {
		winand::Value::Array result;
		result.reserve(values.size());
		for (const auto& value : values) result.push_back(ToValue<T>::Convert(value));
		return winand::Value{ std::move(result) };
	}
};

template<class T, std::size_t N>
struct ToValue<std::array<T, N>> {
	static winand::Value Convert(const std::array<T, N>& values) {
		winand::Value::Array result;
		result.reserve(N);
		for (const auto& value : values) result.push_back(ToValue<T>::Convert(value));
		return winand::Value{ std::move(result) };
	}
};

template<class K, class V, class Compare, class Allocator>
struct ToValue<std::map<K, V, Compare, Allocator>> {
	static winand::Value Convert(const std::map<K, V, Compare, Allocator>& values) {
		winand::Value::Object result;
		for (const auto& [key, value] : values) {
			std::wstring wide_key;
			if constexpr (std::same_as<K, std::wstring>) wide_key = key;
			else if constexpr (std::same_as<K, std::wstring_view>) wide_key = std::wstring(key);
			else if constexpr (std::same_as<K, std::string>) wide_key = detail::Utf8ToWide(key);
			else if constexpr (std::same_as<K, std::string_view>) wide_key = detail::Utf8ToWide(key);
			else static_assert(std::same_as<K, void>, "ToValue<std::map> requires string keys.");
			result.emplace(std::move(wide_key), ToValue<V>::Convert(value));
		}
		return winand::Value{ std::move(result) };
	}
};

template<>
struct ToValue<const char*> {
	static winand::Value Convert(const char* value) {
		return winand::Value{ detail::Utf8ToWide(value ? std::string_view(value) : std::string_view{}) };
	}
};

template<class K, class V, class Hash, class Equal, class Allocator>
struct ToValue<std::unordered_map<K, V, Hash, Equal, Allocator>> {
	static winand::Value Convert(const std::unordered_map<K, V, Hash, Equal, Allocator>& values) {
		winand::Value::Object result;
		for (const auto& [key, value] : values) {
			std::wstring wide_key;
			if constexpr (std::same_as<K, std::wstring>) wide_key = key;
			else if constexpr (std::same_as<K, std::wstring_view>) wide_key = std::wstring(key);
			else if constexpr (std::same_as<K, std::string>) wide_key = detail::Utf8ToWide(key);
			else if constexpr (std::same_as<K, std::string_view>) wide_key = detail::Utf8ToWide(key);
			else static_assert(std::same_as<K, void>, "ToValue<std::unordered_map> requires string keys.");
			result.insert_or_assign(std::move(wide_key), ToValue<V>::Convert(value));
		}
		return winand::Value{ std::move(result) };
	}
};

template<>
struct ToValue<KeyValueList> {
	static winand::Value Convert(const KeyValueList& value) {
		winand::Value::Array entries;
		entries.reserve(value.entries.size());
		for (const auto& entry : value.entries) {
			entries.emplace_back(winand::Value::Object{
				{ L"key", ToValue<std::string>::Convert(entry.key) },
				{ L"value", ToValue<std::string>::Convert(entry.value) }
			});
		}
		return winand::Value{ std::move(entries) };
	}
};

template<>
struct ToValue<Table> {
	static winand::Value Convert(const Table& value) {
		winand::Value::Array columns;
		for (const auto& column : value.columns) columns.push_back(ToValue<std::string>::Convert(column));
		winand::Value::Array rows;
		for (const auto& row : value.rows) {
			winand::Value::Array cells;
			for (const auto& cell : row) cells.push_back(ToValue<std::string>::Convert(cell));
			rows.emplace_back(std::move(cells));
		}
		return winand::Value{ winand::Value::Object{
			{ L"title", ToValue<std::string>::Convert(value.title) },
			{ L"columns", winand::Value{ std::move(columns) } },
			{ L"rows", winand::Value{ std::move(rows) } }
		} };
	}
};

template<>
struct ToValue<Panel> {
	static winand::Value Convert(const Panel& value) {
		return winand::Value{ winand::Value::Object{
			{ L"title", ToValue<std::string>::Convert(value.title) },
			{ L"content", ToValue<std::string>::Convert(value.content) }
		} };
	}
};

template<>
struct ToValue<Columns> {
	static winand::Value Convert(const Columns& value) {
		return ToValue<std::vector<std::string>>::Convert(value.items);
	}
};

template<>
struct ToValue<TreeNode> {
	static winand::Value Convert(const TreeNode& value) {
		return winand::Value{ winand::Value::Object{
			{ L"label", ToValue<std::string>::Convert(value.label) },
			{ L"children", ToValue<std::vector<TreeNode>>::Convert(value.children) }
		} };
	}
};

template<class T, class Enable = void>
struct TextPresenter {
	static void Write(const T& value, const Output& output);
};

class Output {
public:
	class Lease;

	class CancellationToken {
	public:
		CancellationToken() = default;
		[[nodiscard]] bool IsCancellationRequested() const noexcept {
			const auto state = state_.lock();
			if (!state) return true;
			std::scoped_lock lock(state->mutex);
			return state->cancelled || state->finished;
		}
	private:
		explicit CancellationToken(const std::shared_ptr<detail::OutputState>& state)
			: state_(state) {}
		std::weak_ptr<detail::OutputState> state_;
		friend class Lease;
	};

	class Lease {
	public:
		Lease() = default;
		explicit Lease(std::shared_ptr<detail::OutputState> state) : state_(std::move(state)) {
			if (state_) {
				std::scoped_lock lock(state_->mutex);
				if (state_->handler_completed || state_->finished) state_.reset();
				else ++state_->active_leases;
			}
		}
		[[nodiscard]] bool Valid() const noexcept { return static_cast<bool>(state_); }
		Lease(const Lease&) = delete;
		Lease& operator=(const Lease&) = delete;
		Lease(Lease&& other) noexcept : state_(std::exchange(other.state_, {})) {}
		Lease& operator=(Lease&& other) noexcept {
			if (this != &other) {
				Release();
				state_ = std::exchange(other.state_, {});
			}
			return *this;
		}
		~Lease() { Release(); }
		[[nodiscard]] CancellationToken Token() const noexcept {
			return CancellationToken(state_);
		}
		void Release() noexcept {
			if (!state_) return;
			{
				std::scoped_lock lock(state_->mutex);
				if (state_->active_leases > 0) --state_->active_leases;
			}
			state_->completed_condition.notify_all();
			state_.reset();
		}
	private:
		std::shared_ptr<detail::OutputState> state_;
	};

	class Progress {
	public:
		Progress() = default;
		Progress(std::shared_ptr<detail::OutputState> state, std::string label,
			std::optional<std::size_t> total)
			: state_(std::move(state)), lease_(state_), active_(lease_.Valid()),
			label_(std::move(label)), total_(total) {
			if (!state_ || !active_) return;
			bool suppressed = false;
			{
				std::unique_lock lock(state_->mutex);
				if (state_->options.verbosity == Verbosity::quiet) {
					suppressed = true;
				} else {
					id_ = state_->next_progress_id++;
					if (!IsInteractive(*state_)) {
						reported_ = true;
						state_->Enqueue(lock, { label_ + "...\n", true });
					}
				}
			}
			if (suppressed) {
				active_ = false;
				lease_.Release();
			}
		}
		Progress(const Progress&) = delete;
		Progress& operator=(const Progress&) = delete;
		Progress(Progress&& other) noexcept
			: state_(std::exchange(other.state_, {})), lease_(std::move(other.lease_)),
			active_(std::exchange(other.active_, false)), id_(other.id_),
			label_(std::move(other.label_)), total_(other.total_), value_(other.value_),
			reported_(other.reported_) {}
		Progress& operator=(Progress&& other) noexcept {
			if (this != &other) {
				Complete();
				state_ = std::exchange(other.state_, {});
				lease_ = std::move(other.lease_);
				active_ = std::exchange(other.active_, false);
				id_ = other.id_;
				label_ = std::move(other.label_);
				total_ = other.total_;
				value_ = other.value_;
				reported_ = other.reported_;
			}
			return *this;
		}
		~Progress() { Complete(); }

		void SetTotal(std::size_t total) {
			if (!state_ || !active_) return;
			std::unique_lock lock(state_->mutex);
			total_ = total;
			RenderLocked(lock);
		}
		void SetValue(std::size_t value) {
			if (!state_ || !active_) return;
			std::unique_lock lock(state_->mutex);
			value_ = value;
			RenderLocked(lock);
		}
		void Advance(std::size_t amount = 1) {
			if (!state_ || !active_) return;
			std::unique_lock lock(state_->mutex);
			value_ = amount > std::numeric_limits<std::size_t>::max() - value_
				? std::numeric_limits<std::size_t>::max()
				: value_ + amount;
			RenderLocked(lock);
		}
		void Complete() noexcept {
			if (!state_ || !active_) return;
			{
				std::unique_lock lock(state_->mutex);
				if (IsInteractive(*state_)) {
					state_->Enqueue(lock, { "\r\033[2K" + label_ + "... done\n", true });
				} else if (reported_) {
					state_->Enqueue(lock, { label_ + "... done\n", true });
				}
			}
			active_ = false;
			lease_.Release();
		}
	private:
		static bool IsInteractive(const detail::OutputState& state) noexcept {
			return detail::IsInteractive(state.options, *state.standard_error, true);
		}
		void RenderLocked(std::unique_lock<std::mutex>& lock) {
			if (!IsInteractive(*state_)) return;
			std::ostringstream text;
			text << '\r' << label_ << ' ';
			if (total_ && *total_ > 0) {
				const auto ratio = static_cast<long double>(value_) /
					static_cast<long double>(*total_);
				const auto percent = static_cast<unsigned>(std::clamp(ratio * 100.0L, 0.0L, 100.0L));
				text << '[' << percent << "%]";
			} else {
				text << value_;
			}
			state_->Enqueue(lock, { text.str(), true, true, id_ });
		}
		std::shared_ptr<detail::OutputState> state_;
		Lease lease_;
		bool active_{};
		std::uint64_t id_{};
		std::string label_;
		std::optional<std::size_t> total_;
		std::size_t value_{};
		bool reported_{};
	};

	class RecordWriter {
	public:
		RecordWriter() = default;
		explicit RecordWriter(std::shared_ptr<detail::OutputState> state)
			: state_(std::move(state)), lease_(state_), active_(lease_.Valid()) {
			if (!active_) return;
			{
				std::unique_lock lock(state_->mutex);
				if (state_->finished || state_->document_written) {
					active_ = false;
				} else {
					state_->record_mode = true;
					if (state_->options.format == OutputFormat::json && !state_->record_open) {
						state_->Enqueue(lock, { "[", false });
						state_->record_open = true;
					}
				}
			}
			if (!active_) lease_.Release();
		}
		RecordWriter(const RecordWriter&) = delete;
		RecordWriter& operator=(const RecordWriter&) = delete;
		RecordWriter(RecordWriter&& other) noexcept
			: state_(std::exchange(other.state_, {})), lease_(std::move(other.lease_)),
			active_(std::exchange(other.active_, false)) {}
		RecordWriter& operator=(RecordWriter&& other) noexcept {
			if (this != &other) {
				Complete();
				state_ = std::exchange(other.state_, {});
				lease_ = std::move(other.lease_);
				active_ = std::exchange(other.active_, false);
			}
			return *this;
		}
		~RecordWriter() { Complete(); }

		template<class T>
		void Write(const T& value) const {
			if (!active_ || !state_) return;
			if constexpr (requires { ToValue<std::remove_cvref_t<T>>::Convert(value); }) {
				WriteRecordState(state_, ToValue<std::remove_cvref_t<T>>::Convert(value));
			} else {
				{
					std::scoped_lock lock(state_->mutex);
					if (state_->exit_code == 0) state_->exit_code = 1;
				}
				WriteDiagnosticState(state_, DiagnosticLevel::error,
					"this record has no ToValue<T> conversion");
			}
		}

		void Complete() noexcept {
			if (!active_) return;
			active_ = false;
			lease_.Release();
		}

		[[nodiscard]] explicit operator bool() const noexcept { return active_; }

	private:
		std::shared_ptr<detail::OutputState> state_;
		Lease lease_;
		bool active_{};
	};

	explicit Output(std::ostream& standard_output = std::cout,
		std::ostream& standard_error = std::cerr, OutputOptions options = {})
		: state_(std::make_shared<detail::OutputState>()) {
		state_->standard_output = &standard_output;
		state_->standard_error = &standard_error;
		state_->options = std::move(options);
		state_->localization = state_->options.localization;
		if (!state_->options.locale.empty()) state_->localization.SetLocale(state_->options.locale);
		state_->options.locale = state_->localization.RequestedLocale();
		state_->StartWriter();
	}

	[[nodiscard]] OutputOptions Options() const {
		std::scoped_lock lock(state_->mutex);
		return state_->options;
	}
	[[nodiscard]] Localization LocalizationContext() const {
		return state_->localization;
	}
	template<class Catalog>
	void RegisterCatalog() const {
		state_->localization.Register<Catalog>();
	}
	void AddCatalog(std::string_view locale,
		const std::map<std::string, std::string, std::less<>>& entries) const {
		state_->localization.AddCatalog(locale, entries);
	}
	[[nodiscard]] bool AddCatalog(std::string_view locale, const winand::Value& value,
		std::string* error = nullptr) const {
		return state_->localization.AddCatalog(locale, value, error);
	}
	[[nodiscard]] bool LoadCatalog(std::string_view locale,
		const std::filesystem::path& path, std::string* error = nullptr) const {
		return state_->localization.LoadCatalog(locale, path, error);
	}
	[[nodiscard]] std::string Locale() const { return state_->localization.Locale(); }
	[[nodiscard]] std::string RequestedLocale() const { return state_->localization.RequestedLocale(); }
	[[nodiscard]] std::string SystemLocale() const { return state_->localization.SystemLocale(); }
	void SetFallbackLocale(std::string_view locale) const {
		state_->localization.SetFallbackLocale(locale);
	}
	void SetLocale(std::string_view locale) const {
		state_->localization.SetLocale(locale);
		std::scoped_lock lock(state_->mutex);
		state_->options.locale = state_->localization.RequestedLocale();
	}
	void ResetLocale() const {
		state_->localization.ResetLocale();
		std::scoped_lock lock(state_->mutex);
		state_->options.locale = state_->localization.RequestedLocale();
	}
	[[nodiscard]] std::string Translate(std::string_view key, std::string_view fallback = {}) const {
		return state_->localization.Translate(key, fallback);
	}
	[[nodiscard]] std::string FormatMessage(std::string_view key,
		std::initializer_list<FormatArgument> arguments,
		std::string_view fallback = {}) const {
		return state_->localization.Format(key, arguments, fallback);
	}
	[[nodiscard]] std::string TranslatePlural(std::string_view key, std::uint64_t count,
		std::string_view fallback = "{count}") const {
		return state_->localization.TranslatePlural(key, count, fallback);
	}
	[[nodiscard]] bool ColorsEnabled() const {
		std::scoped_lock lock(state_->mutex);
		if (state_->options.color == ColorMode::always) return true;
		if (state_->options.color == ColorMode::never) return false;
		return detail::IsInteractive(
			state_->options, *state_->standard_output, false);
	}
	void WriteStyled(TextStyle style, std::string_view text) const {
		if (style == TextStyle::normal || !ColorsEnabled() ||
			Options().format == OutputFormat::json || Options().format == OutputFormat::jsonl) {
			WriteText(text);
			return;
		}
		std::string_view code;
		switch (style) {
		case TextStyle::normal: code = ""; break;
		case TextStyle::muted: code = "\033[2m"; break;
		case TextStyle::emphasis: code = "\033[1m"; break;
		case TextStyle::info: code = "\033[36m"; break;
		case TextStyle::success: code = "\033[32m"; break;
		case TextStyle::warning: code = "\033[33m"; break;
		case TextStyle::error: code = "\033[31m"; break;
		}
		std::string styled;
		styled.reserve(code.size() + text.size() + 4);
		styled.append(code);
		std::size_t content_end = text.size();
		while (content_end > 0 && (text[content_end - 1] == '\n' || text[content_end - 1] == '\r')) {
			--content_end;
		}
		if (content_end != 0) styled.append(text.data(), content_end);
		styled += "\033[0m";
		if (content_end < text.size()) styled.append(text.data() + content_end, text.size() - content_end);
		WriteText(styled);
	}
	void WriteStyledLine(TextStyle style, std::string_view text) const {
		std::string line(text);
		line.push_back('\n');
		WriteStyled(style, line);
	}
	void WriteLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		WriteText(state_->localization.Format(key, arguments, fallback));
	}
	void WriteLineLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		WriteLine(state_->localization.Format(key, arguments, fallback));
	}
	void StatusLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		WriteDiagnostic(DiagnosticLevel::status, state_->localization.Format(key, arguments, fallback));
	}
	void VerboseLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		WriteDiagnostic(DiagnosticLevel::verbose, state_->localization.Format(key, arguments, fallback));
	}
	void DebugLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		if (Options().verbosity >= Verbosity::debug)
			WriteDiagnostic(DiagnosticLevel::debug, state_->localization.Format(key, arguments, fallback));
	}
	void ErrorLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		SetExitCode(1);
		WriteDiagnostic(DiagnosticLevel::error, state_->localization.Format(key, arguments, fallback));
	}
	void WarningLocalized(std::string_view key, std::string_view fallback = {},
		std::initializer_list<FormatArgument> arguments = {}) const {
		WriteDiagnostic(DiagnosticLevel::warning, state_->localization.Format(key, arguments, fallback));
	}
	void SetFormat(OutputFormat format) const {
		std::scoped_lock lock(state_->mutex);
		state_->options.format = format;
	}
	void SetColor(ColorMode mode) const {
		std::scoped_lock lock(state_->mutex);
		state_->options.color = mode;
	}
	void SetInteractive(InteractiveMode mode) const {
		std::scoped_lock lock(state_->mutex);
		state_->options.interactive = mode;
		state_->options.stdout_interactive.reset();
		state_->options.stderr_interactive.reset();
	}
	void SetVerbosity(Verbosity verbosity) const {
		std::scoped_lock lock(state_->mutex);
		state_->options.verbosity = verbosity;
	}
	[[nodiscard]] bool IsVerbose() const {
		std::scoped_lock lock(state_->mutex);
		return state_->options.verbosity >= Verbosity::verbose;
	}
	[[nodiscard]] bool IsInteractiveOutput() const {
		std::scoped_lock lock(state_->mutex);
		return detail::IsInteractive(
			state_->options, *state_->standard_output, false);
	}
	[[nodiscard]] bool IsInteractiveError() const {
		std::scoped_lock lock(state_->mutex);
		return detail::IsInteractive(
			state_->options, *state_->standard_error, true);
	}
	[[nodiscard]] std::size_t TerminalWidth() const {
		std::scoped_lock lock(state_->mutex);
		return state_->options.terminal_width != 0
			? state_->options.terminal_width
			: detail::DetectTerminalWidth(false);
	}
	void SetExitCode(int code) const {
		std::scoped_lock lock(state_->mutex);
		state_->exit_code = code;
	}
	[[nodiscard]] int ExitCode() const {
		std::scoped_lock lock(state_->mutex);
		return state_->exit_code;
	}
	[[nodiscard]] Lease KeepAlive() const { return Lease(state_); }
	[[nodiscard]] Progress BeginProgress(std::string label,
		std::optional<std::size_t> total = std::nullopt) const {
		return Progress(state_, std::move(label), total);
	}
	[[nodiscard]] RecordWriter BeginRecords() const {
		return RecordWriter(state_);
	}

	void WriteText(std::string_view text) const {
		const auto format = Options().format;
		if (format == OutputFormat::json || format == OutputFormat::jsonl) {
			Write(ToValue<std::string_view>::Convert(text));
			return;
		}
		std::unique_lock lock(state_->mutex);
		if (state_->finished || state_->finishing) return;
		state_->Enqueue(lock, { std::string(text), false });
	}
	void WriteLine(std::string_view text) const {
		const auto format = Options().format;
		if (format == OutputFormat::json || format == OutputFormat::jsonl) {
			Write(text);
			return;
		}
		std::string line(text);
		line.push_back('\n');
		std::unique_lock lock(state_->mutex);
		if (state_->finished || state_->finishing) return;
		state_->Enqueue(lock, { std::move(line), false });
	}
	void Status(std::string_view text) const { WriteDiagnostic(DiagnosticLevel::status, text); }
	void Verbose(std::string_view text) const { WriteDiagnostic(DiagnosticLevel::verbose, text); }
	void Warning(std::string_view text) const { WriteDiagnostic(DiagnosticLevel::warning, text); }
	void Error(std::string_view text) const {
		SetExitCode(1);
		WriteDiagnostic(DiagnosticLevel::error, text);
	}
	void Debug(std::string_view text) const {
		if (Options().verbosity >= Verbosity::debug) WriteDiagnostic(DiagnosticLevel::debug, text);
	}
	void WriteDiagnostic(DiagnosticLevel level, std::string_view text) const {
		WriteDiagnosticState(state_, level, text);
	}

	template<class T>
	void Write(const T& value) const {
		const auto options = Options();
		if (options.format == OutputFormat::json || options.format == OutputFormat::jsonl) {
			if constexpr (requires { ToValue<std::remove_cvref_t<T>>::Convert(value); }) {
				WriteJsonValue(ToValue<std::remove_cvref_t<T>>::Convert(value), true);
			} else {
				Error("this value has no ToValue<T> conversion for JSON output");
			}
		} else {
			TextPresenter<std::remove_cvref_t<T>>::Write(value, *this);
		}
	}

	template<class T>
	void WriteRecord(const T& value) const {
		if constexpr (requires { ToValue<std::remove_cvref_t<T>>::Convert(value); }) {
			WriteRecordState(state_, ToValue<std::remove_cvref_t<T>>::Convert(value));
		} else {
			WriteDiagnostic(DiagnosticLevel::error, "this record has no ToValue<T> conversion");
			SetExitCode(1);
		}
	}

	void Finish() const {
		std::unique_lock lock(state_->mutex);
		if (state_->finished) return;
		if (state_->finishing) {
			state_->completed_condition.wait(lock, [&] { return state_->finished; });
			return;
		}
		state_->finishing = true;
		state_->handler_completed = true;
		lock.unlock();
		state_->completed_condition.notify_all();
		lock.lock();
		state_->completed_condition.wait(lock, [&] {
			return state_->active_leases == 0 || state_->cancelled || state_->transport_failed;
		});
		if (!state_->cancelled && !state_->transport_failed && state_->record_open &&
			state_->options.format == OutputFormat::json) {
			state_->Enqueue(lock, { "]\n", false });
			state_->record_open = false;
		}
		state_->WaitForWrites(lock);
		state_->finished = true;
		lock.unlock();
		state_->completed_condition.notify_all();
		state_->write_space_condition.notify_all();
	}

	void Cancel() const noexcept {
		{
			std::scoped_lock lock(state_->mutex);
			if (state_->finished) return;
			state_->cancelled = true;
			state_->handler_completed = true;
			state_->pending_writes.clear();
			state_->record_open = false;
		}
		state_->completed_condition.notify_all();
		state_->write_space_condition.notify_all();
	}

private:
	static void WriteDiagnosticState(
		const std::shared_ptr<detail::OutputState>& state,
		DiagnosticLevel level,
		std::string_view text) {
		if (!state) return;
		std::unique_lock lock(state->mutex);
		if (state->finished) return;
		const auto verbosity = state->options.verbosity;
		if (level == DiagnosticLevel::debug && verbosity < Verbosity::debug) return;
		if (level == DiagnosticLevel::verbose && verbosity < Verbosity::verbose) return;
		if ((level == DiagnosticLevel::status || level == DiagnosticLevel::warning) && verbosity == Verbosity::quiet) return;
		std::string prefix;
		std::string_view color;
		switch (level) {
		case DiagnosticLevel::status: break;
		case DiagnosticLevel::verbose:
			prefix = state->localization.Translate("cli.diagnostic.verbose", "verbose") + ": ";
			color = "\033[36m";
			break;
		case DiagnosticLevel::warning:
			prefix = state->localization.Translate("cli.diagnostic.warning", "warning") + ": ";
			color = "\033[33m";
			break;
		case DiagnosticLevel::error:
			prefix = state->localization.Translate("cli.diagnostic.error", "error") + ": ";
			color = "\033[31m";
			break;
		case DiagnosticLevel::debug:
			prefix = state->localization.Translate("cli.diagnostic.debug", "debug") + ": ";
			color = "\033[2m";
			break;
		}
		const bool colored = state->options.color == ColorMode::always ||
			(state->options.color == ColorMode::automatic && detail::IsInteractive(
				state->options, *state->standard_error, true));
		std::string rendered;
		if (colored && !color.empty()) rendered.append(color);
		rendered += prefix;
		std::size_t content_end = text.size();
		while (content_end > 0 && (text[content_end - 1] == '\n' || text[content_end - 1] == '\r')) {
			--content_end;
		}
		if (content_end != 0) rendered.append(text.data(), content_end);
		if (colored && !color.empty()) rendered += "\033[0m";
		if (content_end < text.size()) rendered.append(text.data() + content_end, text.size() - content_end);
		if (content_end == text.size() || text.back() != '\n') rendered.push_back('\n');
		state->Enqueue(lock, { std::move(rendered), true });
	}

	static void WriteRecordState(
		const std::shared_ptr<detail::OutputState>& state,
		const winand::Value& converted) {
		if (!state) return;
		std::unique_lock lock(state->mutex);
		if (state->finished || state->document_written) {
			if (state->exit_code == 0) state->exit_code = 1;
			return;
		}
		state->record_mode = true;
		const auto format = state->options.format;
		std::string rendered;
		if (format == OutputFormat::json) {
			if (!state->record_open) {
				rendered.push_back('[');
				state->record_open = true;
			}
			else if (!state->record_first) rendered.push_back(',');
			const auto serialized = winand::JsonSerializer::Serialize(converted, 0);
			const auto utf8 = detail::WideToUtf8(serialized);
			rendered += utf8;
		} else if (format == OutputFormat::jsonl) {
			const auto serialized = winand::JsonSerializer::Serialize(converted, 0);
			const auto utf8 = detail::WideToUtf8(serialized);
			rendered += utf8;
			rendered.push_back('\n');
		} else {
			const auto text = detail::FormatValue(converted);
			rendered += text;
			if (!text.empty() && text.back() != '\n') rendered.push_back('\n');
		}
		state->record_first = false;
		state->Enqueue(lock, { std::move(rendered), false });
	}

	void WriteJsonUnlocked(const winand::Value& value, bool newline) const {
		const auto serialized = winand::JsonSerializer::Serialize(value, 0);
		const auto utf8 = detail::WideToUtf8(serialized);
		std::string rendered = utf8;
		if (newline) rendered.push_back('\n');
		std::unique_lock lock(state_->mutex);
		state_->Enqueue(lock, { std::move(rendered), false });
	}
	void WriteJsonValue(const winand::Value& value, bool newline) const {
		std::unique_lock lock(state_->mutex);
		const auto format = state_->options.format;
		if (state_->finished || state_->record_mode ||
			(format == OutputFormat::json && state_->document_written)) {
			state_->exit_code = state_->exit_code == 0 ? 1 : state_->exit_code;
			return;
		}
		if (format == OutputFormat::json) state_->document_written = true;
		const auto serialized = winand::JsonSerializer::Serialize(value, 0);
		const auto utf8 = detail::WideToUtf8(serialized);
		std::string rendered = utf8;
		if (newline) rendered.push_back('\n');
		state_->Enqueue(lock, { std::move(rendered), false });
	}
	std::shared_ptr<detail::OutputState> state_;
};

template<class T, class Enable>
void TextPresenter<T, Enable>::Write(const T& value, const Output& output) {
	if constexpr (requires { ToValue<T>::Convert(value); }) {
		output.WriteText(detail::FormatValue(ToValue<T>::Convert(value)));
	} else if constexpr (requires(std::ostream& stream) { stream << value; }) {
		std::ostringstream stream;
		stream << value;
		output.WriteText(stream.str());
	} else {
		static_assert(std::same_as<T, void>,
			"No TextPresenter<T> or ToValue<T> customization exists for this output type.");
	}
}

namespace detail {

inline std::vector<std::size_t> MeasureTableColumns(const Table& table) {
	const std::size_t count = std::max(table.columns.size(), [&] {
		std::size_t maximum = 0;
		for (const auto& row : table.rows) maximum = std::max(maximum, row.size());
		return maximum;
	}());
	std::vector<std::size_t> widths(count, 0);
	for (std::size_t index = 0; index < table.columns.size(); ++index)
		widths[index] = DisplayWidthUtf8(table.columns[index]);
	for (const auto& row : table.rows) {
		for (std::size_t index = 0; index < row.size(); ++index)
			widths[index] = std::max(widths[index], DisplayWidthUtf8(row[index]));
	}
	return widths;
}

inline void RenderTableBorder(std::string& result, const std::vector<std::size_t>& widths) {
	result.push_back('+');
	for (const auto width : widths) {
		result.append(width + 2, '-');
		result.push_back('+');
	}
	result.push_back('\n');
}

inline std::string RenderTable(const Table& table) {
	const auto widths = MeasureTableColumns(table);
	std::string result;
	if (!table.title.empty()) result += table.title + "\n";
	if (widths.empty()) return result;
	auto row = [&](const std::vector<std::string>& cells) {
		result.push_back('|');
		for (std::size_t index = 0; index < widths.size(); ++index) {
			const std::string_view cell = index < cells.size() ? std::string_view(cells[index]) : std::string_view{};
			result.push_back(' ');
			result.append(cell);
			const auto cell_width = DisplayWidthUtf8(cell);
			result.append(widths[index] > cell_width ? widths[index] - cell_width : 0, ' ');
			result += " |";
		}
		result.push_back('\n');
	};
	RenderTableBorder(result, widths);
	if (table.show_header && !table.columns.empty()) {
		row(table.columns);
		RenderTableBorder(result, widths);
	}
	for (const auto& item : table.rows) row(item);
	RenderTableBorder(result, widths);
	return result;
}

inline std::string RenderObjectArray(const winand::Value::Array& values, std::size_t depth) {
	std::set<std::wstring, std::less<>> keys;
	for (const auto& value : values) {
		const auto& object = std::get<winand::Value::Object>(value.data);
		for (const auto& [key, ignored] : object) {
			(void)ignored;
			keys.insert(key);
		}
	}
	if (keys.empty()) return {};

	Table table;
	for (const auto& key : keys) table.columns.push_back(WideToUtf8(key));
	for (const auto& value : values) {
		const auto& object = std::get<winand::Value::Object>(value.data);
		std::vector<std::string> row;
		row.reserve(table.columns.size());
		for (const auto& key : keys) {
			const auto field = object.find(key);
			if (field == object.end()) {
				row.emplace_back();
				continue;
			}
			const auto& cell = field->second;
			std::string text;
			if (std::holds_alternative<winand::Value::Object>(cell.data) ||
				std::holds_alternative<winand::Value::Array>(cell.data)) {
				text = FormatValue(cell);
				std::replace(text.begin(), text.end(), '\n', ' ');
				while (!text.empty() && text.back() == ' ') text.pop_back();
			} else {
				text = JsonScalarText(cell);
			}
			row.push_back(std::move(text));
		}
		table.rows.push_back(std::move(row));
	}

	const auto rendered = RenderTable(table);
	if (depth == 0) return rendered;
	std::string indented;
	const std::string prefix(depth * 2, ' ');
	for (const char character : rendered) {
		if (indented.empty() || indented.back() == '\n') indented += prefix;
		indented.push_back(character);
	}
	return indented;
}

inline std::string RenderKeyValues(const KeyValueList& values) {
	std::size_t width = 0;
	for (const auto& item : values.entries) width = std::max(width, DisplayWidthUtf8(item.key));
	std::string result;
	for (const auto& item : values.entries) {
		result += item.key;
		result.append(width - DisplayWidthUtf8(item.key), ' ');
		result += " : ";
		result += item.value;
		result.push_back('\n');
	}
	return result;
}

inline std::string RenderPanel(const Panel& panel) {
	std::vector<std::string_view> lines;
	std::string_view content = panel.content;
	std::size_t start = 0;
	while (start <= content.size()) {
		const auto end = content.find('\n', start);
		lines.push_back(content.substr(start, end == std::string_view::npos ? content.size() - start : end - start));
		if (end == std::string_view::npos) break;
		start = end + 1;
	}
	std::size_t width = DisplayWidthUtf8(panel.title);
	for (const auto line : lines) width = std::max(width, DisplayWidthUtf8(line));
	std::string result = "+-" + std::string(width, '-') + "-+\n";
	if (!panel.title.empty()) {
		result += "| " + panel.title;
		result.append(width - DisplayWidthUtf8(panel.title), ' ');
		result += " |\n";
		result += "+-" + std::string(width, '-') + "-+\n";
	}
	for (const auto line : lines) {
		result += "| " + std::string(line);
		result.append(width - DisplayWidthUtf8(line), ' ');
		result += " |\n";
	}
	result += "+-" + std::string(width, '-') + "-+\n";
	return result;
}

inline std::string RenderColumns(const Columns& columns, std::size_t terminal_width) {
	if (columns.items.empty()) return {};
	std::size_t item_width = 0;
	for (const auto& item : columns.items) item_width = std::max(item_width, DisplayWidthUtf8(item));
	const auto gap = std::max<std::size_t>(1, columns.gap);
	const auto count = std::max<std::size_t>(1, (terminal_width + gap) / (item_width + gap));
	const auto rows = (columns.items.size() + count - 1) / count;
	std::string result;
	for (std::size_t row_index = 0; row_index < rows; ++row_index) {
		for (std::size_t column = 0; column < count; ++column) {
			const auto index = column * rows + row_index;
			if (index >= columns.items.size()) continue;
			result += columns.items[index];
			if (column + 1 < count)
				result.append(item_width - DisplayWidthUtf8(columns.items[index]) + gap, ' ');
		}
		result.push_back('\n');
	}
	return result;
}

inline void RenderTreeNode(const TreeNode& node, std::string& output, std::string prefix, bool last) {
	output += prefix;
	output += last ? "`-- " : "|-- ";
	output += node.label;
	output.push_back('\n');
	const auto child_prefix = prefix + (last ? "    " : "|   ");
	for (std::size_t index = 0; index < node.children.size(); ++index)
		RenderTreeNode(node.children[index], output, child_prefix, index + 1 == node.children.size());
}

inline std::string RenderTree(const TreeNode& root) {
	std::string result = root.label + "\n";
	for (std::size_t index = 0; index < root.children.size(); ++index)
		RenderTreeNode(root.children[index], result, {}, index + 1 == root.children.size());
	return result;
}

} // namespace detail

template<>
struct TextPresenter<Table> {
	static void Write(const Table& value, const Output& output) {
		if (output.IsInteractiveOutput()) {
			if (!value.title.empty()) output.WriteStyledLine(TextStyle::emphasis, value.title);
			auto table = value;
			table.title.clear();
			output.WriteText(detail::RenderTable(table));
			return;
		}
		std::string text;
		const auto append_cell = [&](std::string_view cell) {
			for (const char character : cell) {
				if (character == '\t') text += "\\t";
				else if (character == '\r') text += "\\r";
				else if (character == '\n') text += "\\n";
				else text.push_back(character);
			}
		};
		if (!value.title.empty()) {
			text += value.title;
			text.push_back('\n');
		}
		if (value.show_header) {
			for (std::size_t index = 0; index < value.columns.size(); ++index) {
				if (index != 0) text.push_back('\t');
				append_cell(value.columns[index]);
			}
			text.push_back('\n');
		}
		for (const auto& row : value.rows) {
			for (std::size_t index = 0; index < row.size(); ++index) {
				if (index != 0) text.push_back('\t');
				append_cell(row[index]);
			}
			text.push_back('\n');
		}
		output.WriteText(text);
	}
};

template<>
struct TextPresenter<KeyValueList> {
	static void Write(const KeyValueList& value, const Output& output) {
		output.WriteText(detail::RenderKeyValues(value));
	}
};

template<>
struct TextPresenter<Panel> {
	static void Write(const Panel& value, const Output& output) {
		output.WriteText(detail::RenderPanel(value));
	}
};

template<>
struct TextPresenter<Columns> {
	static void Write(const Columns& value, const Output& output) {
		output.WriteText(detail::RenderColumns(value, output.TerminalWidth()));
	}
};

template<>
struct TextPresenter<TreeNode> {
	static void Write(const TreeNode& value, const Output& output) {
		output.WriteText(detail::RenderTree(value));
	}
};

template<>
struct TextPresenter<winand::Value> {
	static void Write(const winand::Value& value, const Output& output) {
		output.WriteText(detail::FormatValue(value));
	}
};

template<>
struct ValueParser<OutputFormat> {
	static bool parse(std::string_view text, OutputFormat& value, std::string& error) {
		if (text == "auto") value = OutputFormat::automatic;
		else if (text == "text") value = OutputFormat::text;
		else if (text == "json") value = OutputFormat::json;
		else if (text == "jsonl") value = OutputFormat::jsonl;
		else {
			error = "expected auto, text, json, or jsonl";
			return false;
		}
		return true;
	}
};

template<>
struct ValueParser<ColorMode> {
	static bool parse(std::string_view text, ColorMode& value, std::string& error) {
		if (text == "auto") value = ColorMode::automatic;
		else if (text == "always") value = ColorMode::always;
		else if (text == "never") value = ColorMode::never;
		else {
			error = "expected auto, always, or never";
			return false;
		}
		return true;
	}
};

template<>
struct ValueParser<InteractiveMode> {
	static bool parse(std::string_view text, InteractiveMode& value, std::string& error) {
		if (text == "auto") value = InteractiveMode::automatic;
		else if (text == "always") value = InteractiveMode::always;
		else if (text == "never") value = InteractiveMode::never;
		else {
			error = "expected auto, always, or never";
			return false;
		}
		return true;
	}
};

// ============================================================================
// Metadata helpers
// ============================================================================

template<class NameSet>
struct NameMatcher;

template<FixedString... Values>
struct NameMatcher<Names<Values...>> {
	static constexpr bool matches(std::string_view value) noexcept {
		return ((value == Values.view()) || ...);
	}
};

template<class Parameter>
constexpr bool parameter_matches_name(std::string_view value) noexcept {
	if constexpr (is_named_parameter_v<Parameter>) {
		return NameMatcher<typename Parameter::names>::matches(value);
	} else {
		return false;
	}
}

template<class Parameter>
std::string parameter_name() {
	if constexpr (is_named_parameter_v<Parameter>) {
		return "option";
	} else {
		return std::string(Parameter::name.view());
	}
}

template<class Parameter>
void initialize_parameter(Parameter& parameter) {
	if constexpr (has_default_v<Parameter>) {
		using policies = typename PolicyList<Parameter>::type;
		constexpr auto value = FindDefault<policies>::get();
		parameter.value = static_cast<typename Parameter::value_type>(value);
	}
}

template<class Tuple, std::size_t... I>
void initialize_tuple(Tuple& tuple, std::index_sequence<I...>) {
	(initialize_parameter(std::get<I>(tuple)), ...);
}

// ============================================================================
// Validation policies
// ============================================================================

template<class Policy>
struct PolicyValidator {
	template<class Value>
	static bool validate(const Value&, std::string&) {
		return true;
	}
};

template<auto Minimum, auto Maximum>
struct PolicyValidator<Range<Minimum, Maximum>> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if (value >= Minimum && value <= Maximum) {
			return true;
		}
		error = "value is outside the permitted range";
		return false;
	}
};

template<class Value, auto Choice>
bool matches_choice(const Value& value) {
	if constexpr (requires { Choice.view(); }) {
		if constexpr (std::is_same_v<std::remove_cvref_t<Value>, std::string>) {
			return std::string_view(value) == Choice.view();
		} else {
			return false;
		}
	} else {
		return value == Choice;
	}
}

template<auto... Choices>
struct PolicyValidator<OneOf<Choices...>> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if ((matches_choice<Value, Choices>(value) || ...)) {
			return true;
		}
		error = "value is not one of the permitted choices";
		return false;
	}
};

template<std::size_t Minimum>
struct PolicyValidator<MinLength<Minimum>> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if constexpr (requires { value.size(); }) {
			if (value.size() >= Minimum) {
				return true;
			}
			error = "value is shorter than the minimum length";
			return false;
		} else {
			error = "MinLength requires a value with size()";
			return false;
		}
	}
};

template<std::size_t Maximum>
struct PolicyValidator<MaxLength<Maximum>> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if constexpr (requires { value.size(); }) {
			if (value.size() <= Maximum) {
				return true;
			}
			error = "value is longer than the maximum length";
			return false;
		} else {
			error = "MaxLength requires a value with size()";
			return false;
		}
	}
};

template<>
struct PolicyValidator<Exists> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if constexpr (std::is_same_v<std::remove_cvref_t<Value>, std::filesystem::path>) {
			std::error_code code;
			if (std::filesystem::exists(value, code) && !code) {
				return true;
			}
			error = "path does not exist";
			return false;
		} else {
			error = "Exists requires std::filesystem::path";
			return false;
		}
	}
};

template<>
struct PolicyValidator<File> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if constexpr (std::is_same_v<std::remove_cvref_t<Value>, std::filesystem::path>) {
			std::error_code code;
			if (std::filesystem::is_regular_file(value, code) && !code) {
				return true;
			}
			error = "path is not an existing regular file";
			return false;
		} else {
			error = "File requires std::filesystem::path";
			return false;
		}
	}
};

template<>
struct PolicyValidator<Directory> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if constexpr (std::is_same_v<std::remove_cvref_t<Value>, std::filesystem::path>) {
			std::error_code code;
			if (std::filesystem::is_directory(value, code) && !code) {
				return true;
			}
			error = "path is not an existing directory";
			return false;
		} else {
			error = "Directory requires std::filesystem::path";
			return false;
		}
	}
};

template<auto Predicate, FixedString Message>
struct PolicyValidator<Validate<Predicate, Message>> {
	template<class Value>
	static bool validate(const Value& value, std::string& error) {
		if (std::invoke(Predicate, value)) {
			return true;
		}
		error = std::string(Message.view());
		return false;
	}
};

template<class List>
struct ValidatePolicies;

template<>
struct ValidatePolicies<TypeList<>> {
	template<class Value>
	static bool apply(const Value&, std::string&) {
		return true;
	}
};

template<class Head, class... Tail>
struct ValidatePolicies<TypeList<Head, Tail...>> {
	template<class Value>
	static bool apply(const Value& value, std::string& error) {
		if (!PolicyValidator<Head>::validate(value, error)) {
			return false;
		}
		return ValidatePolicies<TypeList<Tail...>>::apply(value, error);
	}
};

template<class Parameter>
bool validate_parameter(const Parameter& parameter, std::string& error) {
	using policies = typename PolicyList<Parameter>::type;
	using value_type = typename Parameter::value_type;
	if constexpr (is_rest_v<Parameter> || is_std_vector_v<value_type>) {
		for (const auto& item : parameter.value) {
			if (!ValidatePolicies<policies>::apply(item, error)) {
				return false;
			}
		}
		return true;
	} else if constexpr (is_std_optional_v<value_type>) {
		if (parameter.value) {
			return ValidatePolicies<policies>::apply(*parameter.value, error);
		}
		return true;
	} else {
		return ValidatePolicies<policies>::apply(parameter.value, error);
	}
}

// ============================================================================
// Help generation
// ============================================================================

template<class T>
constexpr std::string_view value_type_hint() {
	if constexpr (std::is_same_v<T, std::string>) {
		return "text";
	} else if constexpr (std::is_same_v<T, std::filesystem::path>) {
		return "path";
	} else if constexpr (std::is_same_v<T, bool>) {
		return "bool";
	} else if constexpr (std::integral<T>) {
		return "integer";
	} else if constexpr (std::floating_point<T>) {
		return "number";
	} else {
		return "value";
	}
}

template<class NameSet>
struct NamesPrinter;

template<FixedString... Values>
struct NamesPrinter<Names<Values...>> {
	static void print(std::ostream& output) {
		std::size_t index = 0;
		((output << (index++ == 0 ? "" : ", ") << Values.view()), ...);
	}
};

template<class Policy>
struct DescriptionInfo {
	static constexpr bool exists = false;
	static constexpr bool localized = false;
	static constexpr std::string_view value{};
	static constexpr std::string_view key{};
};

template<FixedString Text>
struct DescriptionInfo<Description<Text>> {
	static constexpr bool exists = true;
	static constexpr bool localized = false;
	static constexpr auto text = Text;
	static constexpr std::string_view value = text.view();
	static constexpr std::string_view key{};
};

template<FixedString Key, FixedString Fallback>
struct DescriptionInfo<LocalizedDescription<Key, Fallback>> {
	static constexpr bool exists = true;
	static constexpr bool localized = true;
	static constexpr auto text = Fallback;
	static constexpr std::string_view value = text.view();
	static constexpr std::string_view key = Key.view();
};

template<class List>
struct FindDescription;

template<>
struct FindDescription<TypeList<>> {
	static constexpr bool exists = false;
	static constexpr bool localized = false;
	static constexpr std::string_view value{};
	static constexpr std::string_view key{};
};

template<class Head, class... Tail>
struct FindDescription<TypeList<Head, Tail...>> {
private:
	using head = DescriptionInfo<Head>;
	using tail = FindDescription<TypeList<Tail...>>;

public:
	static constexpr bool exists = head::exists || tail::exists;
	static constexpr bool localized = head::exists ? head::localized : tail::localized;
	static constexpr std::string_view value = head::exists ? head::value : tail::value;
	static constexpr std::string_view key = head::exists ? head::key : tail::key;
};

struct HelpRow {
	std::string signature;
	std::string description;
};

template<class NameSet>
struct HasShortName;

template<FixedString... NamesValue>
struct HasShortName<Names<NamesValue...>> : std::bool_constant<((
	NamesValue.view().size() == 2 && NamesValue.view().front() == '-' &&
	NamesValue.view()[1] != '-') || ...)> {};

template<class Parameter>
HelpRow make_parameter_help_row(bool group_context, const Localization* localization) {
	std::ostringstream signature;
	if constexpr (is_named_parameter_v<Parameter>) {
		signature << (HasShortName<typename Parameter::names>::value ? "  " : "      ");
		NamesPrinter<typename Parameter::names>::print(signature);
		if constexpr (is_option_v<Parameter>) {
			using value_type = typename Parameter::value_type;
			if constexpr (is_std_vector_v<value_type>)
				signature << " <" << value_type_hint<typename IsStdVector<value_type>::value_type>() << "...>";
			else if constexpr (is_std_optional_v<value_type>)
				signature << " <" << value_type_hint<typename IsStdOptional<value_type>::value_type>() << ">";
			else signature << " <" << value_type_hint<value_type>() << ">";
		}
	} else if constexpr (is_positional_v<Parameter>) {
		signature << "  <" << Parameter::name.view() << '>';
	} else if constexpr (is_rest_v<Parameter>) {
		signature << "  <" << Parameter::name.view() << "...>";
	}
	if constexpr (is_required_v<Parameter>)
		signature << " (" << (localization ? localization->Translate("cli.required", "required") : "required") << ")";

	using description = FindDescription<typename PolicyList<Parameter>::type>;
	std::string description_text;
	if constexpr (description::exists) {
		description_text = std::string(description::value);
		if constexpr (description::localized) {
			if (localization) description_text = localization->Translate(description::key, description::value);
		}
	}
	const auto append_note = [&](std::string_view note) {
		if (!description_text.empty()) description_text += " ";
		description_text += "[";
		description_text += note;
		description_text += "]";
	};
	if (group_context && is_named_parameter_v<Parameter>) {
		if constexpr (ParameterInfo<Parameter>::before_subcommand)
			append_note(localization ? localization->Translate("cli.help.before_or_after_subcommand", "before or after subcommand") : "before or after subcommand");
		else append_note(localization ? localization->Translate("cli.help.after_subcommand", "after subcommand") : "after subcommand");
	}
	if (group_context && (is_positional_v<Parameter> || is_rest_v<Parameter>))
		append_note(localization ? localization->Translate("cli.help.selected_command_position", "supplied in the selected command's argument position") : "supplied in the selected command's argument position");
	return {signature.str(), std::move(description_text)};
}

inline void print_help_rows(std::ostream& output, const std::vector<HelpRow>& rows, std::size_t terminal_width) {
	std::size_t signature_width = 0;
	for (const auto& row : rows)
		signature_width = (std::max)(signature_width, detail::DisplayWidthUtf8(row.signature));
	const std::size_t description_column = signature_width + 3;
	constexpr std::size_t minimum_inline_description_width = 24;
	const bool description_fits_first_line = terminal_width >= description_column + minimum_inline_description_width;
	const std::size_t continuation_indent = 10;
	const std::size_t description_indent = description_fits_first_line ? description_column : continuation_indent;
	const std::size_t text_width = terminal_width > description_indent
		? terminal_width - description_indent : 1;
	for (const auto& row : rows) {
		const auto width = detail::DisplayWidthUtf8(row.signature);
		output << row.signature;
		if (row.description.empty()) {
			output << '\n';
			continue;
		}
		if (description_fits_first_line) {
			output << std::string(signature_width - width + 3, ' ');
		} else {
			output << '\n' << std::string(description_indent, ' ');
		}
		std::size_t offset = 0;
		std::size_t line_width = 0;
		while (offset < row.description.size()) {
			while (offset < row.description.size() && row.description[offset] == ' ') ++offset;
			if (offset == row.description.size()) break;
			const auto word_end = row.description.find(' ', offset);
			const auto word_length = (word_end == std::string::npos ? row.description.size() : word_end) - offset;
			const auto word = std::string_view(row.description).substr(offset, word_length);
			const auto word_width = detail::DisplayWidthUtf8(word);
			const auto separator_width = line_width == 0 ? 0u : 1u;
			if (line_width != 0 && line_width + separator_width + word_width > text_width) {
				output << '\n' << std::string(description_indent, ' ');
				line_width = 0;
			}
			if (line_width != 0) {
				output << ' ';
				++line_width;
			}
			output.write(word.data(), static_cast<std::streamsize>(word.size()));
			line_width += word_width;
			offset += word_length;
		}
		output << '\n';
	}
}

template<class List>
struct ParameterPrinter;

template<class... Parameters>
struct ParameterPrinter<TypeList<Parameters...>> {
	static void print(std::ostream& output, bool group_context = false, const Localization* localization = nullptr,
		std::size_t terminal_width = 80) {
		std::vector<HelpRow> rows;
		rows.reserve(sizeof...(Parameters));
		(rows.push_back(make_parameter_help_row<Parameters>(group_context, localization)), ...);
		print_help_rows(output, rows, terminal_width);
	}
};

template<class List>
struct ChildHelpPrinter;

template<FixedString NameSpec>
struct CommandAliasPrinter {
	static void print(std::ostream& output) {
		std::vector<std::string> aliases;
		append_command_aliases<NameSpec>(aliases);
		if (!aliases.empty()) {
			output << " (aliases: ";
			for (std::size_t index = 0; index < aliases.size(); ++index) {
				output << (index == 0 ? "" : ", ") << aliases[index];
			}
			output << ')';
		}
	}
};

template<class Child>
HelpRow make_child_help_row(const Localization* localization) {
	std::ostringstream signature;
	signature << "  " << Child::name.view();
	std::vector<std::string> aliases;
	append_command_aliases<Child::name_spec>(aliases);
	if (!aliases.empty()) {
		signature << " (aliases: ";
		for (std::size_t index = 0; index < aliases.size(); ++index)
			signature << (index == 0 ? "" : ", ") << aliases[index];
		signature << ')';
	}
	std::string description;
	if constexpr (is_group_v<Child>) {
		description = std::string(GroupHelpDescription<Child>::value);
	} else {
		using help_info = CommandHelpInfo<typename Child::help_policy>;
		if constexpr (help_info::localized)
			description = localization ? localization->Translate(help_info::key, Child::help.view()) : std::string(Child::help.view());
		else description = std::string(Child::help.view());
	}
	return {signature.str(), std::move(description)};
}

template<class... Children>
struct ChildHelpPrinter<TypeList<Children...>> {
	static void print(std::ostream& output, const Localization* localization = nullptr,
		std::size_t terminal_width = 80) {
		std::vector<HelpRow> rows;
		rows.reserve(sizeof...(Children));
		(rows.push_back(make_child_help_row<Children>(localization)), ...);
		print_help_rows(output, rows, terminal_width);
	}
};

template<class Parameter>
void print_usage_argument(std::ostream& output) {
	if constexpr (is_positional_v<Parameter>) {
		if constexpr (is_required_v<Parameter>) {
			output << " <" << Parameter::name.view() << ">";
		} else {
			output << " [<" << Parameter::name.view() << ">]";
		}
	} else if constexpr (is_rest_v<Parameter>) {
		if constexpr (is_required_v<Parameter>) {
			output << " <" << Parameter::name.view() << "...>";
		} else {
			output << " [<" << Parameter::name.view() << "...>]";
		}
	}
}

template<class List>
struct CommandUsagePrinter;

template<class... Parameters>
struct CommandUsagePrinter<TypeList<Parameters...>> {
	static void print(std::ostream& output) {
		if constexpr ((is_named_parameter_v<Parameters> || ...)) {
			output << " [options]";
		}
		(print_usage_argument<Parameters>(output), ...);
	}
};

template<class Tree, class GlobalParameters = TypeList<>>
void PrintHelp(std::ostream& output, std::string_view path = {}, const Localization* localization = nullptr,
	std::size_t terminal_width = 80) {
	if (path.empty()) {
		path = Tree::name.view();
	}
	if constexpr (is_group_v<Tree>) {
		output << (localization ? localization->Translate("cli.help.usage", "Usage") : "Usage")
			<< ": " << path << " [" << (localization ? localization->Translate("cli.help.shared_parameters", "shared parameters") : "shared parameters") << "] <"
			<< (localization ? localization->Translate("cli.help.command", "command") : "command") << "> ["
			<< (localization ? localization->Translate("cli.help.arguments", "arguments") : "arguments") << "]\n\n";
		using promoted = typename Tree::promoted_parameters;
		if constexpr (!std::is_same_v<promoted, TypeList<>>) {
			output << (localization ? localization->Translate("cli.help.shared_parameters_heading", "Shared parameters") : "Shared parameters") << ":\n";
			ParameterPrinter<promoted>::print(output, true, localization, terminal_width);
			output << '\n';
		}
		output << (localization ? localization->Translate("cli.help.commands", "Commands") : "Commands") << ":\n";
		ChildHelpPrinter<typename Tree::children>::print(output, localization, terminal_width);
	} else {
		output << (localization ? localization->Translate("cli.help.usage", "Usage") : "Usage") << ": " << path;
		CommandUsagePrinter<typename Tree::parameters>::print(output);
		output << "\n\n";
		if constexpr (!std::is_same_v<typename Tree::parameters, TypeList<>>) {
			output << (localization ? localization->Translate("cli.help.parameters", "Parameters") : "Parameters") << ":\n";
			ParameterPrinter<typename Tree::parameters>::print(output, false, localization, terminal_width);
		}
		using help_info = CommandHelpInfo<typename Tree::help_policy>;
		if constexpr (help_info::localized) {
			const auto description = localization
				? localization->Translate(help_info::key, Tree::help.view())
				: std::string(Tree::help.view());
			if (!description.empty()) output << '\n' << description << '\n';
		} else if constexpr (Tree::help.view().size() > 0) {
			output << '\n' << Tree::help.view() << '\n';
		}
	}
	if constexpr (!std::is_same_v<GlobalParameters, TypeList<>>) {
		output << "\n" << (localization ? localization->Translate("cli.help.global_options", "Global options") : "Global options") << ":\n";
		ParameterPrinter<GlobalParameters>::print(output, false, localization, terminal_width);
	}
}

// ============================================================================
// Extensible global option registry
// ============================================================================

enum class GlobalResult {
	continue_execution,
	stop_execution
};

enum class GlobalPhase : unsigned char {
	configure,
	action,
	finalize
};

struct GlobalContext {
	Output& output;
	std::string_view command_path;
	void (*show_help)(Output&, std::string_view){};

	void ShowHelp() const {
		if (show_help) show_help(output, command_path);
	}
};

template<class Parameter, auto Handler, GlobalPhase Phase = GlobalPhase::action>
struct GlobalOption {
	using parameter = Parameter;
	static constexpr auto handler = Handler;
	static constexpr GlobalPhase phase = Phase;
	static_assert(is_named_parameter_v<Parameter>,
		"GlobalOption requires an Option<T,...> or Flag<...> descriptor.");
};

template<class... Extensions>
struct GlobalOptions {};

template<class Registry, class... Additional>
struct ExtendGlobalOptions;

template<class... Existing, class... Additional>
struct ExtendGlobalOptions<GlobalOptions<Existing...>, Additional...> {
	using type = GlobalOptions<Existing..., Additional...>;
};

template<class Registry, class... Additional>
using ExtendGlobalOptionsT = typename ExtendGlobalOptions<Registry, Additional...>::type;

template<class Registry>
struct GlobalOptionTraits;

template<class... Extensions>
struct GlobalOptionTraits<GlobalOptions<Extensions...>> {
	using extensions = TypeList<Extensions...>;
	using parameters = TypeList<typename Extensions::parameter...>;
	static constexpr std::size_t count = sizeof...(Extensions);
};

template<class Tree, class GlobalParameters>
winand::Value HelpDocument(std::string_view path, const Localization* localization);

template<class Tree, class GlobalParameters>
void WriteHelp(Output& output, std::string_view path) {
	const auto localization = output.LocalizationContext();
	const auto format = output.Options().format;
	if (format == OutputFormat::json || format == OutputFormat::jsonl) {
		output.Write(HelpDocument<Tree, GlobalParameters>(path, &localization));
	} else {
		std::ostringstream stream;
		PrintHelp<Tree, GlobalParameters>(stream, path, &localization, output.TerminalWidth());
		output.WriteText(stream.str());
	}
}

template<class Tree, class GlobalParameters>
void WriteHelpToOutput(Output& output, std::string_view path) {
	const auto localization = output.LocalizationContext();
	const auto format = output.Options().format;
	if (format == OutputFormat::json || format == OutputFormat::jsonl) {
		output.Write(HelpDocument<Tree, GlobalParameters>(path, &localization));
	} else {
		std::ostringstream stream;
		PrintHelp<Tree, GlobalParameters>(stream, path, &localization, output.TerminalWidth());
		output.WriteText(stream.str());
	}
}

template<class Extension>
struct GlobalCallback {
	template<class Parameter>
	static GlobalResult apply(GlobalContext& context, const Parameter& parameter) {
		using result_type = std::invoke_result_t<decltype(Extension::handler), GlobalContext&, const Parameter&>;
		if constexpr (std::is_void_v<result_type>) {
			std::invoke(Extension::handler, context, parameter);
			return GlobalResult::continue_execution;
		} else {
			static_assert(std::same_as<result_type, GlobalResult>,
				"A global option callback must return void or cli::GlobalResult.");
			return std::invoke(Extension::handler, context, parameter);
		}
	}
};

template<class Extensions>
struct GlobalInvoker;

template<>
struct GlobalInvoker<TypeList<>> {
	template<GlobalPhase Phase, std::size_t I = 0, class Tuple>
	static GlobalResult apply(GlobalContext&, const Tuple&) {
		return GlobalResult::continue_execution;
	}
};

template<class Head, class... Tail>
struct GlobalInvoker<TypeList<Head, Tail...>> {
	template<GlobalPhase Phase, std::size_t I = 0, class Tuple>
	static GlobalResult apply(GlobalContext& context, const Tuple& values) {
		GlobalResult current = GlobalResult::continue_execution;
		if constexpr (Head::phase == Phase) {
			current = GlobalCallback<Head>::apply(context, std::get<I>(values));
		}
		if (current == GlobalResult::stop_execution) return current;
		return GlobalInvoker<TypeList<Tail...>>::template apply<Phase, I + 1>(context, values);
	}
};

// Configuration hooks always run before action hooks, regardless of where an
// application inserts its extensions. This makes --format/--locale effective
// for --help and --version without parser-specific special cases.
template<class Extensions, class Tuple>
GlobalResult ApplyGlobalExtensions(GlobalContext& context, const Tuple& values) {
	const auto configured = GlobalInvoker<Extensions>::template apply<GlobalPhase::configure>(context, values);
	if (configured == GlobalResult::stop_execution) return configured;
	const auto action = GlobalInvoker<Extensions>::template apply<GlobalPhase::action>(context, values);
	const auto finalized = GlobalInvoker<Extensions>::template apply<GlobalPhase::finalize>(context, values);
	return action == GlobalResult::stop_execution || finalized == GlobalResult::stop_execution
		? GlobalResult::stop_execution : GlobalResult::continue_execution;
}

using HelpFlag = Flag<Names<"-h", "--help">, LocalizedDescription<"cli.option.help", "Show this help message">>;
using VerboseFlag = Flag<Names<"-V", "--verbose">,
	LocalizedDescription<"cli.option.verbose", "Increase output verbosity; repeat for debug output">,
	Repeatable, OneOfGroup<VerbositySelection>>;
using QuietFlag = Flag<Names<"-q", "--quiet">,
	LocalizedDescription<"cli.option.quiet", "Suppress status and warning messages">,
	OneOfGroup<VerbositySelection>>;
using NoColorFlag = Flag<Names<"--no-color">,
	LocalizedDescription<"cli.option.no_color", "Disable colored output">,
	OneOfGroup<ColorSelection>>;
using OutputFormatOption = Option<OutputFormat, Names<"--format", "--output-format">,
	LocalizedDescription<"cli.option.output", "Select output format with --format: auto, text, json, or jsonl">,
	DefaultValue<OutputFormat::automatic>, OneOfGroup<OutputFormatSelection>>;
using ColorModeOption = Option<ColorMode, Names<"--color">,
	LocalizedDescription<"cli.option.color", "Color policy: auto, always, or never">,
	DefaultValue<ColorMode::automatic>, OneOfGroup<ColorSelection>>;
using InteractiveModeOption = Option<InteractiveMode, Names<"--interactive">,
	LocalizedDescription<"cli.option.interactive", "Interactive rendering: auto, always, or never">,
	DefaultValue<InteractiveMode::automatic>>;
using LocaleOption = Option<std::string, Names<"--locale">,
	LocalizedDescription<"cli.option.locale", "Select a language or locale, such as en or bn-BD">>;

inline void ConfigureOutputFormat(GlobalContext& context, const OutputFormatOption& parameter) {
	if (parameter.specified) context.output.SetFormat(parameter.value);
}

inline void ConfigureColor(GlobalContext& context, const ColorModeOption& parameter) {
	if (parameter.specified) context.output.SetColor(parameter.value);
}

inline void ConfigureInteractive(GlobalContext& context, const InteractiveModeOption& parameter) {
	if (parameter.specified) context.output.SetInteractive(parameter.value);
}

inline void ConfigureLocale(GlobalContext& context, const LocaleOption& parameter) {
	if (parameter.specified && !parameter.value.empty()) context.output.SetLocale(parameter.value);
}

inline void ConfigureVerbose(GlobalContext& context, const VerboseFlag& parameter) {
	if (parameter.value) {
		context.output.SetVerbosity(parameter.occurrences > 1 ? Verbosity::debug : Verbosity::verbose);
	}
}

inline void ConfigureQuiet(GlobalContext& context, const QuietFlag& parameter) {
	if (parameter.value) context.output.SetVerbosity(Verbosity::quiet);
}

inline void ConfigureNoColor(GlobalContext& context, const NoColorFlag& parameter) {
	if (parameter.value) context.output.SetColor(ColorMode::never);
}

inline GlobalResult ShowHelp(GlobalContext& context, const HelpFlag& parameter) {
	if (!parameter.value) return GlobalResult::continue_execution;
	context.ShowHelp();
	return GlobalResult::stop_execution;
}

using HelpOption = GlobalOption<HelpFlag, &ShowHelp, GlobalPhase::action>;
using VerboseOption = GlobalOption<VerboseFlag, &ConfigureVerbose, GlobalPhase::configure>;
using QuietOption = GlobalOption<QuietFlag, &ConfigureQuiet, GlobalPhase::configure>;
using NoColorOption = GlobalOption<NoColorFlag, &ConfigureNoColor, GlobalPhase::configure>;
using OutputFormatExtension = GlobalOption<OutputFormatOption, &ConfigureOutputFormat, GlobalPhase::configure>;
using ColorModeExtension = GlobalOption<ColorModeOption, &ConfigureColor, GlobalPhase::configure>;
using InteractiveModeExtension = GlobalOption<InteractiveModeOption, &ConfigureInteractive, GlobalPhase::configure>;
using LocaleExtension = GlobalOption<LocaleOption, &ConfigureLocale, GlobalPhase::configure>;

using DefaultGlobalOptions = GlobalOptions<
	OutputFormatExtension,
	ColorModeExtension,
	InteractiveModeExtension,
	LocaleExtension,
	VerboseOption,
	QuietOption,
	NoColorOption,
	HelpOption>;

using VersionFlag = Flag<Names<"-v", "--version">, LocalizedDescription<"cli.option.version", "Show version information">>;

template<FixedString Version>
inline GlobalResult ShowVersion(GlobalContext& context, const VersionFlag& parameter) {
	if (!parameter.value) return GlobalResult::continue_execution;
	context.output.WriteLine(Version.view());
	return GlobalResult::stop_execution;
}

template<FixedString Version>
using VersionOption = GlobalOption<VersionFlag, &ShowVersion<Version>, GlobalPhase::action>;

template<class Registry>
using GlobalParameters = typename GlobalOptionTraits<Registry>::parameters;

template<class Registry>
using GlobalExtensions = typename GlobalOptionTraits<Registry>::extensions;

// ============================================================================
// Suggestions and completion metadata
// ============================================================================

template<class NameSet>
struct NameCollector;

template<FixedString... Values>
struct NameCollector<Names<Values...>> {
	static void append(std::vector<std::string>& values) {
		(values.emplace_back(Values.view()), ...);
	}
};

template<class Parameter>
void append_parameter_names(std::vector<std::string>& values) {
	if constexpr (is_named_parameter_v<Parameter>) {
		NameCollector<typename Parameter::names>::append(values);
	}
}

template<class List>
struct ParameterNameCollector;

template<class... Parameters>
struct ParameterNameCollector<TypeList<Parameters...>> {
	static void append(std::vector<std::string>& values) {
		(append_parameter_names<Parameters>(values), ...);
	}
};

inline std::size_t suggestion_distance(std::string_view left, std::string_view right) {
	// Optimal-string-alignment distance: unlike basic Levenshtein distance,
	// it treats a single adjacent transposition as one edit ("pakcage" -> "package").
	const std::size_t rows = left.size() + 1;
	const std::size_t columns = right.size() + 1;
	std::vector<std::size_t> matrix(rows * columns);
	const auto at = [&](std::size_t row, std::size_t column) -> std::size_t& {
		return matrix[row * columns + column];
	};
	for (std::size_t row = 0; row < rows; ++row) {
		at(row, 0) = row;
	}
	for (std::size_t column = 0; column < columns; ++column) {
		at(0, column) = column;
	}
	for (std::size_t row = 1; row < rows; ++row) {
		for (std::size_t column = 1; column < columns; ++column) {
			const auto cost = left[row - 1] == right[column - 1] ? 0u : 1u;
			at(row, column) = std::min({
				at(row - 1, column) + 1,
				at(row, column - 1) + 1,
				at(row - 1, column - 1) + cost
			});
			if (row > 1 && column > 1 &&
				left[row - 1] == right[column - 2] &&
				left[row - 2] == right[column - 1]) {
				at(row, column) = std::min(at(row, column), at(row - 2, column - 2) + 1);
			}
		}
	}
	return at(left.size(), right.size());
}

inline std::string closest_suggestion(std::string_view input, const std::vector<std::string>& candidates) {
	if (input.empty() || candidates.empty()) {
		return {};
	}
	std::size_t best_distance = std::numeric_limits<std::size_t>::max();
	std::string best;
	bool tied = false;
	for (const auto& candidate : candidates) {
		const auto distance = suggestion_distance(input, candidate);
		if (distance < best_distance) {
			best_distance = distance;
			best = candidate;
			tied = false;
		} else if (distance == best_distance && candidate != best) {
			tied = true;
		}
	}
	const std::size_t limit = input.size() <= 2 ? 0 : input.size() <= 4 ? 1 : 2;
	return best_distance <= limit && !tied ? best : std::string{};
}

template<class... Children>
void append_child_names(TypeList<Children...>, std::vector<std::string>& values) {
	((values.emplace_back(Children::name.view()),
		append_command_aliases<Children::name_spec>(values)), ...);
}

template<class Child>
constexpr bool matches_child_name(std::string_view token) noexcept {
	return command_name_matches<Child::name_spec>(token);
}

template<class List>
void append_unique_candidates(const List&, std::vector<std::string>& values) {
	std::sort(values.begin(), values.end());
	values.erase(std::unique(values.begin(), values.end()), values.end());
}

// ============================================================================
// Runtime parsing primitives
// ============================================================================

template<class T>
inline constexpr bool is_named_parameter_v2 = is_option_v<T> || is_flag_v<T>;

struct OptionParseState {
	enum Value : int {
		not_matched = 0,
		matched = 1,
		failed = -1
	};
};

[[nodiscard]] inline bool starts_with_option(std::string_view text) noexcept {
	return text.size() > 1 && text.front() == '-';
}

[[nodiscard]] inline bool looks_like_negative_number(std::string_view text) noexcept {
	if (text.size() < 2 || text.front() != '-') {
		return false;
	}
	double value{};
	const auto [end, error] = std::from_chars(
		text.data(), text.data() + text.size(), value, std::chars_format::general);
	return error == std::errc{} && end == text.data() + text.size();
}

[[nodiscard]] inline std::pair<std::string_view, std::string_view> split_option(std::string_view token) noexcept {
	const auto equals = token.find('=');
	if (equals == std::string_view::npos) {
		return { token, {} };
	}
	return { token.substr(0, equals), token.substr(equals + 1) };
}

template<class Parameter>
bool parse_parameter_value(std::string_view text, Parameter& parameter, std::string& error) {
	return ValueParser<typename Parameter::value_type>::parse(text, parameter.value, error);
}

template<class NameSet>
struct FirstName;

template<FixedString First, FixedString... Rest>
struct FirstName<Names<First, Rest...>> {
	static constexpr auto value = First;
};

template<class NameSet>
struct FirstLongName;

template<FixedString Only>
struct FirstLongName<Names<Only>> {
	static constexpr auto value = Only;
};

template<FixedString First, FixedString Second, FixedString... Rest>
struct FirstLongName<Names<First, Second, Rest...>> {
	static constexpr auto value = [] {
		if constexpr (First.view().starts_with("--")) return First;
		else return FirstLongName<Names<Second, Rest...>>::value;
	}();
};

template<std::size_t I, class... Parameters>
int parse_option_recursive(
	std::string_view name,
	std::string_view inline_value,
	bool has_inline_value,
	std::size_t& argument_index,
	const std::vector<std::string_view>& arguments,
	std::tuple<Parameters...>& values,
	std::array<bool, sizeof...(Parameters)>& seen,
	std::string& error) {
	if constexpr (I >= sizeof...(Parameters)) {
		return OptionParseState::not_matched;
	} else {
		using parameter_type = std::tuple_element_t<I, std::tuple<Parameters...>>;
		if constexpr (is_named_parameter_v2<parameter_type>) {
			if (parameter_matches_name<parameter_type>(name)) {
				if (seen[I]) {
					if constexpr (!is_repeatable_v<parameter_type>) {
						error = "option '" + std::string(name) + "' was specified more than once";
						return OptionParseState::failed;
					}
				}
				bool group_conflict = false;
				std::string conflicting_name;
				[&]<std::size_t... J>(std::index_sequence<J...>) {
					(( [&] {
						using other_type = std::tuple_element_t<J, std::tuple<Parameters...>>;
						if constexpr (J != I && is_named_parameter_v2<other_type> &&
							shares_one_of_group_v<parameter_type, other_type>) {
							if (seen[J]) {
								group_conflict = true;
								conflicting_name = std::string(FirstLongName<typename other_type::names>::value.view());
							}
						}
					}()), ...);
				}(std::make_index_sequence<sizeof...(Parameters)>{});
				if (group_conflict) {
					error = "option '" + conflicting_name + "' cannot be combined with '" + std::string(name) + "'";
					return OptionParseState::failed;
				}
				if constexpr (is_flag_v<parameter_type>) {
					if (has_inline_value) {
						if (!parse_parameter_value(inline_value, std::get<I>(values), error)) {
							error = "invalid value for '" + std::string(name) + "': " + error;
							return OptionParseState::failed;
						}
					} else {
						std::get<I>(values).value = true;
					}
					++std::get<I>(values).occurrences;
				} else {
					std::string_view value = inline_value;
					if (!has_inline_value) {
						if (argument_index + 1 >= arguments.size()) {
							error = "option '" + std::string(name) + "' requires a value";
							return OptionParseState::failed;
						}
						value = arguments[++argument_index];
					}
					if (!parse_parameter_value(value, std::get<I>(values), error)) {
						error = "invalid value for '" + std::string(name) + "': " + error;
						return OptionParseState::failed;
					}
				}
				if constexpr (is_option_v<parameter_type>) std::get<I>(values).specified = true;
				seen[I] = true;
				return OptionParseState::matched;
			}
		}
		return parse_option_recursive<I + 1>(name, inline_value, has_inline_value,
			argument_index, arguments, values, seen, error);
	}
}

template<std::size_t I = 0, class... Parameters>
int assign_positional_recursive(
	std::size_t wanted_position,
	std::string_view token,
	bool positional_only,
	std::tuple<Parameters...>& values,
	std::array<bool, sizeof...(Parameters)>& seen,
	std::string& error) {
	if constexpr (I >= sizeof...(Parameters)) {
		return 0;
	} else {
		using parameter_type = std::tuple_element_t<I, std::tuple<Parameters...>>;
		if constexpr (is_positional_v<parameter_type>) {
			if (wanted_position == 0) {
				if (!parse_parameter_value(token, std::get<I>(values), error)) {
					error = "invalid value for positional '" + std::string(parameter_type::name.view()) + "': " + error;
					return -1;
				}
				seen[I] = true;
				return 1;
			}
			return assign_positional_recursive<I + 1>(wanted_position - 1, token, positional_only, values, seen, error);
		} else if constexpr (is_rest_v<parameter_type>) {
			if (wanted_position == 0) {
				if constexpr (contains_v<AfterSeparator, typename PolicyList<parameter_type>::type>) {
					if (!positional_only) {
						error = "rest arguments must follow '--'";
						return -1;
					}
				}
				typename parameter_type::value_type item{};
				if (!ValueParser<typename parameter_type::value_type>::parse(token, item, error)) {
					error = "invalid value for rest argument '" + std::string(parameter_type::name.view()) + "': " + error;
					return -1;
				}
				std::get<I>(values).value.push_back(std::move(item));
				seen[I] = true;
				return 2;
			}
			return assign_positional_recursive<I + 1>(wanted_position - 1, token, positional_only, values, seen, error);
		} else {
			return assign_positional_recursive<I + 1>(wanted_position, token, positional_only, values, seen, error);
		}
	}
}

template<class T>
struct IsFixedStringType : std::false_type {};

template<std::size_t N>
struct IsFixedStringType<FixedString<N>> : std::true_type {};

template<class Parameter>
void initialize_default(Parameter& parameter) {
	if constexpr (has_default_v<Parameter>) {
		constexpr auto value = FindDefault<typename PolicyList<Parameter>::type>::get();
		using value_type = typename Parameter::value_type;
		if constexpr (IsFixedStringType<std::remove_cv_t<decltype(value)>>::value) {
			if constexpr (std::is_same_v<value_type, std::string>) {
				parameter.value.assign(value.view());
			} else if constexpr (std::is_same_v<value_type, std::filesystem::path>) {
				std::u8string utf8;
				for (const char character : value.view()) {
					utf8.push_back(static_cast<char8_t>(character));
				}
				parameter.value = std::filesystem::path(utf8);
			} else {
				static_assert(std::is_same_v<value_type, std::string>,
					"FixedString defaults are supported for std::string and std::filesystem::path.");
			}
		} else {
			parameter.value = static_cast<value_type>(value);
		}
	}
}

template<class Tuple, std::size_t... I>
void initialize_defaults(Tuple& values, std::index_sequence<I...>) {
	(initialize_default(std::get<I>(values)), ...);
}

template<class Parameter>
std::string parameter_display_name() {
	if constexpr (is_named_parameter_v<Parameter>) {
		return std::string(FirstName<typename Parameter::names>::value.view());
	} else {
		return std::string(Parameter::name.view());
	}
}

template<std::size_t I = 0, class... Parameters>
bool check_required_and_validate(
	const std::tuple<Parameters...>& values,
	const std::array<bool, sizeof...(Parameters)>& seen,
	std::string& error) {
	if constexpr (I >= sizeof...(Parameters)) {
		return true;
	} else {
		using parameter_type = std::tuple_element_t<I, std::tuple<Parameters...>>;
		if constexpr (is_required_v<parameter_type>) {
			if (!seen[I]) {
				error = "required parameter '" + parameter_display_name<parameter_type>() + "' is missing";
				return false;
			}
		}
		if (!validate_parameter(std::get<I>(values), error)) {
			if constexpr (is_named_parameter_v2<parameter_type>) {
				error = "invalid option value: " + error;
			}
			return false;
		}
		return check_required_and_validate<I + 1>(values, seen, error);
	}
}

template<class List>
struct TupleFromList;

template<class... Ts>
struct TupleFromList<TypeList<Ts...>> {
	using type = std::tuple<Ts...>;
};

// ============================================================================
// Group pre-parser: accepts only promoted options/flags before a subcommand
// ============================================================================

template<class ParameterList>
struct BeforeOptionScanner;

template<class... Parameters>
struct BeforeOptionScanner<TypeList<Parameters...>> {
	static bool lookup(std::string_view name, bool& takes_value) {
		bool matched = false;
		(( [&] {
			if (!matched && parameter_matches_name<Parameters>(name)) {
				matched = true;
				takes_value = is_option_v<Parameters>;
			}
		}()), ...);
		return matched;
	}

	static int consume(
		std::string_view token,
		const std::vector<std::string_view>& arguments,
		std::size_t& index,
		std::string& error) {
		const auto [name, inline_value] = split_option(token);
		const bool has_inline_value = token.find('=') != std::string_view::npos;
		bool takes_value = false;

		if (lookup(name, takes_value)) {
			if (takes_value && !has_inline_value) {
				if (index + 1 >= arguments.size()) {
					error = "option '" + std::string(name) + "' requires a value";
					return -1;
				}
				++index;
			}
			return 1;
		}

		// Bundled short flags: -abc means -a -b -c. A value-taking
		// short option consumes the remaining characters as its value.
		if (name.size() > 2 && name.front() == '-' && !name.starts_with("--")) {
			bool any_matched = false;
			for (std::size_t position = 1; position < name.size(); ++position) {
				const char short_name[] { '-', name[position], '\0' };
				bool short_takes_value = false;
				if (!lookup(std::string_view(short_name, 2), short_takes_value)) {
					if (!any_matched) {
						return 0;
					}
					error = "unknown short option '" + std::string(short_name, 2) + "' in bundle '" + std::string(token) + "'";
					return -1;
				}
				any_matched = true;
				if (short_takes_value) {
					const auto attached = name.substr(position + 1);
					if (attached.empty()) {
						if (index + 1 >= arguments.size()) {
							error = "option '" + std::string(short_name, 2) + "' requires a value";
							return -1;
						}
						++index;
					}
					return 1;
				}
			}
			return any_matched ? 1 : 0;
		}
		return 0;
	}
};

// ============================================================================
// Execution and recursive command dispatch
// ============================================================================

template<class Tree, class InheritedOptions = TypeList<>, class Registry = DefaultGlobalOptions>
int ExecuteTree(
	const std::vector<std::string_view>& arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	Output& output);

template<class List>
struct ParameterListParser;

template<class... Parameters>
struct ParameterListParser<TypeList<Parameters...>> {
	using tuple_type = std::tuple<Parameters...>;

	static int parse_option(
		std::string_view name,
		std::string_view inline_value,
		bool has_inline_value,
		std::size_t& argument_index,
		const std::vector<std::string_view>& arguments,
		tuple_type& values,
		std::array<bool, sizeof...(Parameters)>& seen,
		std::string& error) {
		return parse_option_recursive<0, Parameters...>(name, inline_value, has_inline_value,
			argument_index, arguments, values, seen, error);
	}

	static bool lookup(std::string_view name, bool& takes_value) {
		bool matched = false;
		(( [&] {
			if (!matched && parameter_matches_name<Parameters>(name)) {
				matched = true;
				takes_value = is_option_v<Parameters>;
			}
		}()), ...);
		return matched;
	}

	static int parse_token(
		std::string_view token,
		std::size_t& argument_index,
		const std::vector<std::string_view>& arguments,
		tuple_type& values,
		std::array<bool, sizeof...(Parameters)>& seen,
		std::string& error) {
		const auto [name, inline_value] = split_option(token);
		const bool has_inline_value = token.find('=') != std::string_view::npos;
		bool takes_value = false;

		if (lookup(name, takes_value)) {
			return parse_option(name, inline_value, has_inline_value, argument_index,
				arguments, values, seen, error);
		}

		if (name.size() > 2 && name.front() == '-' && !name.starts_with("--")) {
			if (has_inline_value) {
				error = "do not combine an equals-value with a short-option bundle; use '-x=value' for a single option";
				return OptionParseState::failed;
			}
			bool any_matched = false;
			for (std::size_t position = 1; position < name.size(); ++position) {
				const char short_name[] { '-', name[position], '\0' };
				bool short_takes_value = false;
				if (!lookup(std::string_view(short_name, 2), short_takes_value)) {
					if (!any_matched) {
						return OptionParseState::not_matched;
					}
					error = "unknown short option '" + std::string(short_name, 2) + "' in bundle '" + std::string(token) + "'";
					return OptionParseState::failed;
				}
				any_matched = true;

				if (short_takes_value) {
					auto attached = name.substr(position + 1);
					if (attached.starts_with('=')) {
						attached.remove_prefix(1);
					}
					return parse_option(std::string_view(short_name, 2), attached,
						!attached.empty(), argument_index, arguments, values, seen, error);
				}

				// A flag can be bundled with other flags, but a value suffix
				// belongs to no flag. Explicit values remain available as -f=false.
				if (position + 1 == name.size()) {
					return parse_option(std::string_view(short_name, 2), {}, false,
						argument_index, arguments, values, seen, error);
				}
				const auto next = name[position + 1];
				if (next == '=') {
					error = "a bundled flag cannot take an attached value; use '" + std::string(short_name, 2) + "=true' separately";
					return OptionParseState::failed;
				}
				const int result = parse_option(std::string_view(short_name, 2), {}, false,
					argument_index, arguments, values, seen, error);
				if (result < 0) {
					return result;
				}
			}
			return any_matched ? OptionParseState::matched : OptionParseState::not_matched;
		}

		return OptionParseState::not_matched;
	}

	static int assign_positional(
		std::size_t positional_index,
		std::string_view token,
		bool positional_only,
		tuple_type& values,
		std::array<bool, sizeof...(Parameters)>& seen,
		std::string& error) {
		return assign_positional_recursive<0>(positional_index, token, positional_only, values, seen, error);
	}

	static bool validate(
		const tuple_type& values,
		const std::array<bool, sizeof...(Parameters)>& seen,
		std::string& error) {
		return check_required_and_validate(values, seen, error);
	}
};


template<std::size_t Offset, class Tuple, std::size_t... I>
auto TupleTailImpl(Tuple&& values, std::index_sequence<I...>) {
	using tuple_type = std::remove_cvref_t<Tuple>;
	return std::tuple<std::tuple_element_t<Offset + I, tuple_type>...>(
		std::get<Offset + I>(std::forward<Tuple>(values))...);
}

template<std::size_t Offset, class Tuple>
auto TupleTail(Tuple&& values) {
	using tuple_type = std::remove_cvref_t<Tuple>;
	constexpr std::size_t count = std::tuple_size_v<tuple_type> - Offset;
	return TupleTailImpl<Offset>(std::forward<Tuple>(values), std::make_index_sequence<count>{});
}

template<class Tuple, std::size_t... I>
auto TuplePrefixImpl(Tuple&& values, std::index_sequence<I...>) {
	return std::tuple<std::tuple_element_t<I, std::remove_cvref_t<Tuple>>...>(
		std::get<I>(std::forward<Tuple>(values))...);
}

template<std::size_t Count, class Tuple>
auto TuplePrefix(Tuple&& values) {
	return TuplePrefixImpl(std::forward<Tuple>(values), std::make_index_sequence<Count>{});
}

template<std::size_t Offset, std::size_t Count, std::size_t N>
std::array<bool, Count> ArraySlice(const std::array<bool, N>& values) {
	std::array<bool, Count> result{};
	for (std::size_t i = 0; i < Count; ++i) result[i] = values[Offset + i];
	return result;
}

template<class Tree, class GlobalParameterList>
void HelpOutputThunk(Output& output, std::string_view path) {
	WriteHelp<Tree, GlobalParameterList>(output, path);
}

template<class NameSet>
struct HelpNamesSchema;

template<FixedString... NamesValue>
struct HelpNamesSchema<Names<NamesValue...>> {
	static winand::Value Convert() {
		winand::Value::Array names;
		(names.emplace_back(ToValue<std::string_view>::Convert(NamesValue.view())), ...);
		return winand::Value{std::move(names)};
	}
};

template<class Parameter>
winand::Value HelpParameterSchema(const Localization* localization) {
	std::string kind;
	std::string value_hint;
	if constexpr (is_flag_v<Parameter>) {
		kind = "flag";
	} else if constexpr (is_option_v<Parameter>) {
		kind = "option";
		using value_type = typename Parameter::value_type;
		value_hint = "<";
		if constexpr (is_std_vector_v<value_type>) {
			value_hint += value_type_hint<typename IsStdVector<value_type>::value_type>();
			value_hint += "...";
		} else if constexpr (is_std_optional_v<value_type>) {
			value_hint += value_type_hint<typename IsStdOptional<value_type>::value_type>();
		} else {
			value_hint += value_type_hint<value_type>();
		}
		value_hint += ">";
	} else if constexpr (is_positional_v<Parameter>) {
		kind = "positional";
	} else {
		kind = "rest";
	}
	using description = FindDescription<typename PolicyList<Parameter>::type>;
	std::string description_text;
	if constexpr (description::exists) {
		description_text = std::string(description::value);
		if constexpr (description::localized) {
			if (localization) description_text = localization->Translate(description::key, description::value);
		}
	}
	winand::Value::Array names;
	if constexpr (is_named_parameter_v<Parameter>) {
		auto name_values = HelpNamesSchema<typename Parameter::names>::Convert();
		names = std::move(std::get<winand::Value::Array>(name_values.data));
	}
	winand::Value::Object result{
		{L"kind", ToValue<std::string>::Convert(kind)},
		{L"names", winand::Value{std::move(names)}},
		{L"value_hint", ToValue<std::string>::Convert(value_hint)},
		{L"description", ToValue<std::string>::Convert(description_text)},
		{L"required", ToValue<bool>::Convert(is_required_v<Parameter>)}
	};
	if constexpr (is_positional_v<Parameter> || is_rest_v<Parameter>)
		result.emplace(L"name", ToValue<std::string_view>::Convert(Parameter::name.view()));
	return winand::Value{std::move(result)};
}

template<class List>
struct HelpParameterListSchema;

template<class... Parameters>
struct HelpParameterListSchema<TypeList<Parameters...>> {
	static winand::Value Convert(const Localization* localization) {
		winand::Value::Array values;
		values.reserve(sizeof...(Parameters));
		(values.push_back(HelpParameterSchema<Parameters>(localization)), ...);
		return winand::Value{std::move(values)};
	}
};

template<class Child>
winand::Value HelpChildSchema(const Localization* localization) {
	std::vector<std::string> aliases;
	append_command_aliases<Child::name_spec>(aliases);
	std::string description;
	if constexpr (is_group_v<Child>) {
		description = std::string(GroupHelpDescription<Child>::value);
	} else {
		using help_info = CommandHelpInfo<typename Child::help_policy>;
		if constexpr (help_info::localized)
			description = localization ? localization->Translate(help_info::key, Child::help.view()) : std::string(Child::help.view());
		else description = std::string(Child::help.view());
	}
	return winand::Value{winand::Value::Object{
		{L"name", ToValue<std::string_view>::Convert(Child::name.view())},
		{L"aliases", ToValue<std::vector<std::string>>::Convert(aliases)},
		{L"description", ToValue<std::string>::Convert(description)},
		{L"kind", ToValue<std::string>::Convert(is_group_v<Child> ? "group" : "command")}
	}};
}

template<class List>
struct HelpChildrenSchema;

template<class... Children>
struct HelpChildrenSchema<TypeList<Children...>> {
	static winand::Value Convert(const Localization* localization) {
		winand::Value::Array values;
		values.reserve(sizeof...(Children));
		(values.push_back(HelpChildSchema<Children>(localization)), ...);
		return winand::Value{std::move(values)};
	}
};

template<class Tree, class GlobalParameters>
winand::Value HelpDocument(std::string_view path, const Localization* localization) {
	std::ostringstream usage;
	usage << path;
	if constexpr (is_group_v<Tree>) {
		usage << " [" << (localization
			? localization->Translate("cli.help.shared_parameters", "shared parameters")
			: "shared parameters") << "] <" << (localization
			? localization->Translate("cli.help.command", "command")
			: "command") << "> [" << (localization
			? localization->Translate("cli.help.arguments", "arguments")
			: "arguments") << "]";
	} else {
		CommandUsagePrinter<typename Tree::parameters>::print(usage);
	}
	winand::Value::Object document{
		{L"usage", ToValue<std::string>::Convert(usage.str())},
		{L"global_options", HelpParameterListSchema<GlobalParameters>::Convert(localization)}
	};
	if constexpr (is_group_v<Tree>) {
		document.emplace(L"commands", HelpChildrenSchema<typename Tree::children>::Convert(localization));
		document.emplace(L"shared_parameters", HelpParameterListSchema<typename Tree::promoted_parameters>::Convert(localization));
	} else {
		document.emplace(L"parameters", HelpParameterListSchema<typename Tree::parameters>::Convert(localization));
		using help_info = CommandHelpInfo<typename Tree::help_policy>;
		std::string description;
		if constexpr (help_info::localized)
			description = localization ? localization->Translate(help_info::key, Tree::help.view()) : std::string(Tree::help.view());
		else description = std::string(Tree::help.view());
		document.emplace(L"description", ToValue<std::string>::Convert(description));
	}
	return winand::Value{std::move(document)};
}

template<class Tree, class Registry>
GlobalContext MakeGlobalContext(Output& output, std::string_view path) {
	return GlobalContext{
		.output = output,
		.command_path = path,
		.show_help = &HelpOutputThunk<Tree, GlobalParameters<Registry>>
	};
}

struct GlobalParseResult {
	GlobalResult action = GlobalResult::continue_execution;
	bool valid = true;
};

template<class Tree, class Registry>
GlobalParseResult ParseAndApplyGlobals(
	const std::vector<std::string_view>& tokens,
	std::string_view path,
	Output& output) {
	using parameter_list = GlobalParameters<Registry>;
	using parser = ParameterListParser<parameter_list>;
	using tuple_type = typename parser::tuple_type;

	static_assert(UniqueParameterNamesInList<parameter_list>::value,
		"Global options cannot reuse an alias.");
	static_assert(ValidParameterList<parameter_list>::value,
		"Every global option and flag must declare valid names.");
	static_assert([]<class... Parameters>(TypeList<Parameters...>) {
		return ((is_named_parameter_v<Parameters> && !is_required_v<Parameters>) && ...);
	}(parameter_list{}),
		"Global options must be optional named options or flags.");

	tuple_type values{};
	std::array<bool, std::tuple_size_v<tuple_type>> seen{};
	initialize_defaults(values, std::make_index_sequence<std::tuple_size_v<tuple_type>>{});
	std::string error;

	for (std::size_t index = 0; index < tokens.size(); ++index) {
		if (tokens[index] == "--") {
			error = "global options cannot appear after '--'";
			output.Error(error);
			return { GlobalResult::stop_execution, false };
		}
		const auto result = parser::parse_token(tokens[index], index, tokens, values, seen, error);
		if (result <= 0) {
			if (result == 0) error = "unrecognized global option '" + std::string(tokens[index]) + "'";
			output.Error(error);
			return { GlobalResult::stop_execution, false };
		}
	}

	if (!parser::validate(values, seen, error)) {
		output.Error(error);
		return { GlobalResult::stop_execution, false };
	}

	auto context = MakeGlobalContext<Tree, Registry>(output, path);
	const auto action = ApplyGlobalExtensions<GlobalExtensions<Registry>>(context, values);
	return { action, true };
}

template<class ParameterList>
std::vector<std::string_view> ExtractGlobalTokens(
	const std::vector<std::string_view>& tokens) {
	std::vector<std::string_view> result;
	for (std::size_t index = 0; index < tokens.size(); ++index) {
		const auto token = tokens[index];
		if (!starts_with_option(token) || token == "--") continue;
		const auto original_index = index;
		std::string ignored_error;
		const int consumed = BeforeOptionScanner<ParameterList>::consume(
			token, tokens, index, ignored_error);
		if (consumed > 0) {
			result.push_back(token);
			if (index > original_index) result.push_back(tokens[index]);
		} else {
			index = original_index;
		}
	}
	return result;
}

template<class CommandType, class Registry>
int ExecuteCommand(
	const std::vector<std::string_view>& arguments,
	std::string_view path,
	Output& output) {
	using global_parameters = GlobalParameters<Registry>;
	using local_parameters = typename CommandType::parameters;
	using all_parameters = typename Concat<global_parameters, local_parameters>::type;
	using parser = ParameterListParser<all_parameters>;
	using tuple_type = typename parser::tuple_type;
	using global_parser = ParameterListParser<global_parameters>;
	using local_parser = ParameterListParser<local_parameters>;
	constexpr std::size_t global_count = GlobalOptionTraits<Registry>::count;
	constexpr std::size_t local_count = std::tuple_size_v<typename local_parser::tuple_type>;

	static_assert(UniqueParameterNamesInList<all_parameters>::value,
		"Global options and command parameters cannot share option aliases.");

	tuple_type values{};
	std::array<bool, std::tuple_size_v<tuple_type>> seen{};
	initialize_defaults(values, std::make_index_sequence<std::tuple_size_v<tuple_type>>{});

	bool positional_only = false;
	std::size_t positional_index = 0;
	std::string parse_error;

	for (std::size_t i = 0; i < arguments.size(); ++i) {
		const auto token = arguments[i];
		if (!positional_only && token == "--") {
			positional_only = true;
			continue;
		}
		if (!positional_only && starts_with_option(token) && !looks_like_negative_number(token)) {
			const auto [name, ignored_inline_value] = split_option(token);
			(void)ignored_inline_value;
			const int state = parser::parse_token(token, i, arguments, values, seen, parse_error);
			if (state < 0) {
				output.Error(parse_error);
				WriteHelpToOutput<CommandType, global_parameters>(output, path);
				return 2;
			}
			if (state > 0) continue;

			std::vector<std::string> candidates;
			ParameterNameCollector<all_parameters>::append(candidates);
			const auto suggestion = closest_suggestion(name, candidates);
			std::string message = "unknown option '" + std::string(name) + "'";
			if (!suggestion.empty()) message += ". Did you mean '" + suggestion + "'?";
			output.Error(message);
			WriteHelpToOutput<CommandType, global_parameters>(output, path);
			return 2;
		}

		const int assigned = parser::assign_positional(
			positional_index, token, positional_only, values, seen, parse_error);
		if (assigned == 0) {
			output.Error("unexpected argument '" + std::string(token) + "'");
			WriteHelpToOutput<CommandType, global_parameters>(output, path);
			return 2;
		}
		if (assigned < 0) {
			output.Error(parse_error);
			WriteHelpToOutput<CommandType, global_parameters>(output, path);
			return 2;
		}
		if (assigned == 1) ++positional_index;
	}

	auto global_values = TuplePrefix<global_count>(values);
	auto local_values = TupleTail<global_count>(std::move(values));
	const auto global_seen = ArraySlice<0, global_count>(seen);
	const auto local_seen = ArraySlice<global_count, local_count>(seen);
	std::string validation_error;
	if (!global_parser::validate(global_values, global_seen, validation_error)) {
		output.Error(validation_error);
		return 2;
	}

	auto context = MakeGlobalContext<CommandType, Registry>(output, path);
	const auto global_action = ApplyGlobalExtensions<GlobalExtensions<Registry>>(
		context, global_values);
	if (global_action == GlobalResult::stop_execution) return output.ExitCode();

	if (!local_parser::validate(local_values, local_seen, validation_error)) {
		output.Error(validation_error);
		WriteHelpToOutput<CommandType, global_parameters>(output, path);
		return 2;
	}

	if constexpr (CommandType::accepts_output) {
		std::apply([&](auto&... parameters) {
			if constexpr (std::is_void_v<typename CommandType::result_type>) {
				std::invoke(CommandType::handler, parameters..., output);
			} else {
				const int result = static_cast<int>(
					std::invoke(CommandType::handler, parameters..., output));
				if (result != 0 || output.ExitCode() == 0) output.SetExitCode(result);
			}
		}, local_values);
	} else {
		std::apply([&](auto&... parameters) {
			if constexpr (std::is_void_v<typename CommandType::result_type>) {
				std::invoke(CommandType::handler, parameters...);
			} else {
				const int result = static_cast<int>(
					std::invoke(CommandType::handler, parameters...));
				if (result != 0 || output.ExitCode() == 0) output.SetExitCode(result);
			}
		}, local_values);
	}
	return output.ExitCode();
}

// -----------------------------------------------------------------------------
// Recursive command dispatch
// -----------------------------------------------------------------------------

template<class Child, class NextInherited, class Registry>
int ExecuteSelectedChild(
	const std::vector<std::string_view>& remaining_arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	Output& output) {
	if constexpr (is_group_v<Child>) {
		return ExecuteTree<Child, NextInherited, Registry>(
			remaining_arguments, inherited_tokens, path, output);
	} else {
		std::vector<std::string_view> all_arguments;
		all_arguments.reserve(inherited_tokens.size() + remaining_arguments.size());
		all_arguments.insert(all_arguments.end(), inherited_tokens.begin(), inherited_tokens.end());
		all_arguments.insert(all_arguments.end(), remaining_arguments.begin(), remaining_arguments.end());
		return ExecuteCommand<Child, Registry>(all_arguments, path, output);
	}
}

template<class GroupType, class NextInherited, class Registry, std::size_t I = 0, class... Children>
int DispatchChild(
	TypeList<Children...>,
	std::string_view child_name,
	const std::vector<std::string_view>& remaining_arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	Output& output) {
	if constexpr (I >= sizeof...(Children)) {
		std::vector<std::string> candidates;
		append_child_names(TypeList<Children...>{}, candidates);
		const auto suggestion = closest_suggestion(child_name, candidates);
		std::string message = "unknown command '" + std::string(child_name) + "'";
		if (!suggestion.empty()) message += ". Did you mean '" + suggestion + "'?";
		output.Error(message);
		WriteHelpToOutput<GroupType, GlobalParameters<Registry>>(output, path);
		return 2;
	} else {
		using child_type = std::tuple_element_t<I, std::tuple<Children...>>;
		if (matches_child_name<child_type>(child_name)) {
			const std::string child_path = std::string(path) + " " + std::string(child_type::name.view());
			return ExecuteSelectedChild<child_type, NextInherited, Registry>(
				remaining_arguments, inherited_tokens, child_path, output);
		}
		return DispatchChild<GroupType, NextInherited, Registry, I + 1>(
			TypeList<Children...>{}, child_name, remaining_arguments,
			inherited_tokens, path, output);
	}
}

template<class Tree, class InheritedOptions, class Registry>
int ExecuteTree(
	const std::vector<std::string_view>& arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	Output& output) {
	using global_parameters = GlobalParameters<Registry>;
	if constexpr (!is_group_v<Tree>) {
		std::vector<std::string_view> all_arguments;
		all_arguments.reserve(inherited_tokens.size() + arguments.size());
		all_arguments.insert(all_arguments.end(), inherited_tokens.begin(), inherited_tokens.end());
		all_arguments.insert(all_arguments.end(), arguments.begin(), arguments.end());
		return ExecuteCommand<Tree, Registry>(all_arguments, path, output);
	} else {
		using allowed_before = typename ConcatUnique<
			global_parameters,
			InheritedOptions,
			typename Tree::before_subcommand_parameters>::type;
		static_assert(UniqueParameterNamesInList<allowed_before>::value,
			"Global options, inherited options, and group-promoted options cannot share aliases.");

		std::vector<std::string_view> local_promoted_tokens;
		for (std::size_t i = 0; i < arguments.size(); ++i) {
			const auto token = arguments[i];
			if (starts_with_option(token)) {
				const std::size_t previous_index = i;
				std::string scan_error;
				const int consumed = BeforeOptionScanner<allowed_before>::consume(
					token, arguments, i, scan_error);
				if (consumed < 0) {
					output.Error(scan_error);
					WriteHelpToOutput<Tree, global_parameters>(output, path);
					return 2;
				}
				if (consumed == 0) {
					const auto [name, ignored] = split_option(token);
					(void)ignored;
					std::vector<std::string> candidates;
					ParameterNameCollector<allowed_before>::append(candidates);
					const auto suggestion = closest_suggestion(name, candidates);
					std::string message = "option '" + std::string(name) +
						"' is not available before this subcommand";
					if (!suggestion.empty() && suggestion != name)
						message += ". Did you mean '" + suggestion + "'?";
					output.Error(message);
					WriteHelpToOutput<Tree, global_parameters>(output, path);
					return 2;
				}
				local_promoted_tokens.push_back(token);
				if (i > previous_index) local_promoted_tokens.push_back(arguments[i]);
				continue;
			}

			if (token == "--") {
				output.Error("expected a subcommand before '--'");
				WriteHelpToOutput<Tree, global_parameters>(output, path);
				return 2;
			}

			std::vector<std::string_view> promoted_tokens;
			promoted_tokens.reserve(inherited_tokens.size() + local_promoted_tokens.size());
			promoted_tokens.insert(promoted_tokens.end(), inherited_tokens.begin(), inherited_tokens.end());
			promoted_tokens.insert(promoted_tokens.end(), local_promoted_tokens.begin(), local_promoted_tokens.end());

			std::vector<std::string_view> remaining_arguments(
				arguments.begin() + static_cast<std::ptrdiff_t>(i + 1), arguments.end());
			return DispatchChild<Tree, allowed_before, Registry>(
				typename Tree::children{}, token, remaining_arguments,
				promoted_tokens, path, output);
		}

		std::vector<std::string_view> all_promoted_tokens;
		all_promoted_tokens.reserve(inherited_tokens.size() + local_promoted_tokens.size());
		all_promoted_tokens.insert(all_promoted_tokens.end(), inherited_tokens.begin(), inherited_tokens.end());
		all_promoted_tokens.insert(all_promoted_tokens.end(), local_promoted_tokens.begin(), local_promoted_tokens.end());
		const auto global_tokens = ExtractGlobalTokens<global_parameters>(all_promoted_tokens);
		const auto applied = ParseAndApplyGlobals<Tree, Registry>(global_tokens, path, output);
		if (!applied.valid) return 2;
		if (applied.action == GlobalResult::stop_execution) return output.ExitCode();

		WriteHelp<Tree, global_parameters>(output, path);
		return output.ExitCode();
	}
}

// ============================================================================
// Shell completion
// ============================================================================

enum class Shell {
	bash,
	zsh,
	powershell
};

template<class ParameterList>
struct OptionLookup;

template<class... Parameters>
struct OptionLookup<TypeList<Parameters...>> {
	static bool find(std::string_view name, bool& takes_value) {
		if constexpr (sizeof...(Parameters) == 0) {
			(void)name;
			(void)takes_value;
			return false;
		} else {
			bool matched = false;
			(( [&] {
				if (!matched && parameter_matches_name<Parameters>(name)) {
					matched = true;
					takes_value = is_option_v<Parameters>;
				}
			}()), ...);
			return matched;
		}
	}
};

template<class Parameter>
void append_parameter_value_completions(
	const CompletionContext& context,
	std::vector<std::string>& candidates) {
	using policies = typename PolicyList<Parameter>::type;
	DynamicCompletionPolicy<policies>::append(context, candidates);
}

template<class ParameterList>
struct DynamicParameterCompletion;

template<class... Parameters>
struct DynamicParameterCompletion<TypeList<Parameters...>> {
	static bool for_option(
		std::string_view name,
		const CompletionContext& context,
		std::vector<std::string>& candidates) {
		if constexpr (sizeof...(Parameters) == 0) {
			(void)name;
			(void)context;
			(void)candidates;
			return false;
		} else {
			bool matched = false;
			(( [&] {
				if constexpr (is_option_v<Parameters>) {
					if (!matched && parameter_matches_name<Parameters>(name)) {
						matched = true;
						append_parameter_value_completions<Parameters>(context, candidates);
					}
				}
			}()), ...);
			return matched;
		}
	}

	static bool for_positional(
		std::size_t positional_index,
		const CompletionContext& context,
		std::vector<std::string>& candidates) {
		if constexpr (sizeof...(Parameters) == 0) {
			(void)positional_index;
			(void)context;
			(void)candidates;
			return false;
		} else {
			std::size_t current = 0;
			bool matched = false;
			(( [&] {
				if (!matched) {
					if constexpr (is_positional_v<Parameters>) {
						if (current == positional_index) {
							matched = true;
							auto parameter_context = context;
							parameter_context.parameter = Parameters::name.view();
							append_parameter_value_completions<Parameters>(parameter_context, candidates);
						}
						++current;
					} else if constexpr (is_rest_v<Parameters>) {
						if (positional_index >= current) {
							matched = true;
							auto parameter_context = context;
							parameter_context.parameter = Parameters::name.view();
							append_parameter_value_completions<Parameters>(parameter_context, candidates);
						}
						++current;
					}
				}
			}()), ...);
			return matched;
		}
	}
};

inline CompletionContext make_completion_context(
	std::string_view command_path,
	std::string_view parameter,
	std::string_view prefix,
	std::string_view insertion_prefix,
	const std::vector<std::string_view>& words,
	std::size_t cursor) {
	const auto count = std::min(cursor, words.size());
	return CompletionContext{
		.command_path = command_path,
		.parameter = parameter,
		.prefix = prefix,
		.insertion_prefix = insertion_prefix,
		.arguments = std::span<const std::string_view>(words.data(), count)
	};
}

template<class ParameterList>
bool complete_inline_value(
	const std::vector<std::string_view>& words,
	std::size_t cursor,
	std::string_view command_path,
	std::vector<std::string>& candidates) {
	if (cursor >= words.size()) {
		return false;
	}

	const auto token = words[cursor];
	const auto [name, inline_value] = split_option(token);
	if (token.find('=') != std::string_view::npos) {
		const auto context = make_completion_context(
			command_path, name, inline_value, name == token ? std::string_view{} : token.substr(0, name.size() + 1),
			words, cursor);
		return DynamicParameterCompletion<ParameterList>::for_option(name, context, candidates);
	}

	// In a short-option bundle, the suffix after the first value-taking option
	// belongs to that option: -abcDpre -> -abcD<candidate>.
	if (token.size() > 2 && token.front() == '-' && !token.starts_with("--")) {
		for (std::size_t position = 1; position < token.size(); ++position) {
			const char short_name[] { '-', token[position], '\0' };
			bool takes_value = false;
			if (!OptionLookup<ParameterList>::find(std::string_view(short_name, 2), takes_value)) {
				break;
			}
			if (takes_value) {
				auto value_prefix = token.substr(position + 1);
				auto insertion_prefix = token.substr(0, position + 1);
				if (value_prefix.starts_with('=')) {
					value_prefix.remove_prefix(1);
					insertion_prefix = token.substr(0, position + 2);
				}
				const auto context = make_completion_context(
					command_path, std::string_view(short_name, 2), value_prefix,
					insertion_prefix, words, cursor);
				return DynamicParameterCompletion<ParameterList>::for_option(
					std::string_view(short_name, 2), context, candidates);
			}
		}
	}
	return false;
}

template<class ParameterList>
bool complete_pending_value(
	const std::vector<std::string_view>& words,
	std::size_t start,
	std::size_t cursor,
	std::string_view command_path,
	std::vector<std::string>& candidates,
	bool stop_at_first_positional = false) {
	for (std::size_t index = start; index < cursor; ++index) {
		const auto token = words[index];
		if (!starts_with_option(token) || token == "--") {
			if (stop_at_first_positional) {
				return false;
			}
			continue;
		}

		const auto [name, ignored_value] = split_option(token);
		(void)ignored_value;
		const bool has_inline_value = token.find('=') != std::string_view::npos;
		bool takes_value = false;
		if (OptionLookup<ParameterList>::find(name, takes_value)) {
			if (takes_value && !has_inline_value) {
				if (index + 1 >= cursor) {
					const auto prefix = cursor < words.size() ? words[cursor] : std::string_view{};
					const auto context = make_completion_context(
						command_path, name, prefix, {}, words, cursor);
					DynamicParameterCompletion<ParameterList>::for_option(name, context, candidates);
					return true;
				}
				++index;
			}
			continue;
		}

		if (name.size() > 2 && name.front() == '-' && !name.starts_with("--")) {
			for (std::size_t position = 1; position < name.size(); ++position) {
				const char short_name[] { '-', name[position], '\0' };
				bool short_takes_value = false;
				if (!OptionLookup<ParameterList>::find(std::string_view(short_name, 2), short_takes_value)) {
					break;
				}
				if (short_takes_value) {
					const auto attached = name.substr(position + 1);
					if (attached.empty()) {
						if (index + 1 >= cursor) {
							const auto prefix = cursor < words.size() ? words[cursor] : std::string_view{};
							const auto context = make_completion_context(
								command_path, std::string_view(short_name, 2), prefix, {}, words, cursor);
							DynamicParameterCompletion<ParameterList>::for_option(
								std::string_view(short_name, 2), context, candidates);
							return true;
						}
						++index;
					}
					break;
				}
			}
		}
	}
	return false;
}

template<class ParameterList>
std::size_t count_completed_positionals(
	const std::vector<std::string_view>& words,
	std::size_t start,
	std::size_t cursor) {
	std::size_t positional_count = 0;
	bool positional_only = false;
	for (std::size_t index = start; index < cursor; ++index) {
		const auto token = words[index];
		if (!positional_only && token == "--") {
			positional_only = true;
			continue;
		}
		if (!positional_only && starts_with_option(token) && !looks_like_negative_number(token)) {
			const auto [name, ignored] = split_option(token);
			(void)ignored;
			const bool has_inline_value = token.find('=') != std::string_view::npos;
			bool takes_value = false;
			if (OptionLookup<ParameterList>::find(name, takes_value)) {
				if (takes_value && !has_inline_value && index + 1 < cursor) {
					++index;
				}
				continue;
			}
			if (name.size() > 2 && name.front() == '-' && !name.starts_with("--")) {
				for (std::size_t position = 1; position < name.size(); ++position) {
					const char short_name[] { '-', name[position], '\0' };
					bool short_takes_value = false;
					if (!OptionLookup<ParameterList>::find(std::string_view(short_name, 2), short_takes_value)) {
						break;
					}
					if (short_takes_value && position + 1 == name.size() && index + 1 < cursor) {
						++index;
					}
					if (short_takes_value) break;
				}
				continue;
			}
		}
		++positional_count;
	}
	return positional_count;
}

inline void append_prefix_matches(
	const std::vector<std::string>& candidates,
	std::string_view prefix,
	std::vector<std::string>& output) {
	for (const auto& candidate : candidates) {
		if (candidate.starts_with(prefix)) {
			output.push_back(candidate);
		}
	}
}

template<class... Children>
bool is_child_token(TypeList<Children...>, std::string_view token) {
	return (matches_child_name<Children>(token) || ...);
}

template<class Tree, class Inherited = TypeList<>>
void CompleteTree(
	const std::vector<std::string_view>& words,
	std::size_t cursor,
	std::size_t start,
	std::vector<std::string>& candidates,
	std::string_view command_path);

template<class Inherited, class... Children>
bool CompleteChild(
	TypeList<Children...>,
	std::string_view token,
	const std::vector<std::string_view>& words,
	std::size_t cursor,
	std::size_t next_start,
	std::vector<std::string>& candidates,
	std::string_view command_path) {
	bool found = false;
	(( [&] {
		if (!found && matches_child_name<Children>(token)) {
			found = true;
			const std::string child_path = std::string(command_path) + " " + std::string(Children::name.view());
			CompleteTree<Children, Inherited>(words, cursor, next_start, candidates, child_path);
		}
	}()), ...);
	return found;
}

template<class Tree, class Inherited>
void CompleteTree(
	const std::vector<std::string_view>& words,
	std::size_t cursor,
	std::size_t start,
	std::vector<std::string>& candidates,
	std::string_view command_path) {
	const std::string_view prefix = cursor < words.size() ? words[cursor] : std::string_view{};
	if constexpr (is_group_v<Tree>) {
		using allowed_before = typename ConcatUnique<
			Inherited,
			typename Tree::before_subcommand_parameters>::type;

		bool child_already_selected = false;
		std::size_t probe = start;
		while (probe < cursor) {
			const auto token = words[probe];
			if (starts_with_option(token) && token != "--") {
				std::string ignored_error;
				const int consumed = BeforeOptionScanner<allowed_before>::consume(
					token, words, probe, ignored_error);
				if (consumed > 0) {
					++probe;
					continue;
				}
				break;
			}
			if (token == "--") {
				break;
			}
			child_already_selected = is_child_token(typename Tree::children{}, token);
			break;
		}
		if (!child_already_selected) {
			if (complete_inline_value<allowed_before>(words, cursor, command_path, candidates)) {
				return;
			}
			if (complete_pending_value<allowed_before>(words, start, cursor, command_path, candidates, true)) {
				return;
			}
		}

		std::size_t index = start;
		while (index < cursor) {
			const auto token = words[index];
			if (starts_with_option(token)) {
				if (token == "--") {
					return;
				}
				std::string ignored_error;
				const int consumed = BeforeOptionScanner<allowed_before>::consume(
					token, words, index, ignored_error);
				if (consumed <= 0 || index >= cursor) {
					return;
				}
				++index;
				continue;
			}

			if (!CompleteChild<allowed_before>(typename Tree::children{}, token,
				words, cursor, index + 1, candidates, command_path)) {
				return;
			}
			return;
		}

		if (prefix.empty() || starts_with_option(prefix)) {
			std::vector<std::string> parameter_candidates;
			ParameterNameCollector<allowed_before>::append(parameter_candidates);
			parameter_candidates.emplace_back("-h");
			parameter_candidates.emplace_back("--help");
			append_prefix_matches(parameter_candidates, prefix, candidates);
		}
		if (prefix.empty() || !starts_with_option(prefix)) {
			std::vector<std::string> child_candidates;
			append_child_names(typename Tree::children{}, child_candidates);
			append_prefix_matches(child_candidates, prefix, candidates);
		}
	} else {
		using allowed_parameters = typename ConcatUnique<Inherited, typename Tree::parameters>::type;
		if (complete_inline_value<allowed_parameters>(words, cursor, command_path, candidates)) {
			return;
		}
		if (complete_pending_value<allowed_parameters>(words, start, cursor, command_path, candidates)) {
			return;
		}
		const auto command_words_begin = words.begin() + static_cast<std::ptrdiff_t>(std::min(start, words.size()));
		const auto command_words_end = words.begin() + static_cast<std::ptrdiff_t>(std::min(cursor, words.size()));
		const bool positional_only = std::find(command_words_begin, command_words_end, "--") != command_words_end;
		const bool prefix_is_option = starts_with_option(prefix) &&
			!looks_like_negative_number(prefix) && prefix != "--";
		if (!positional_only && (prefix.empty() || prefix_is_option)) {
			std::vector<std::string> parameter_candidates;
			ParameterNameCollector<allowed_parameters>::append(parameter_candidates);
			parameter_candidates.emplace_back("-h");
			parameter_candidates.emplace_back("--help");
			append_prefix_matches(parameter_candidates, prefix, candidates);
		}
		if (positional_only || !prefix_is_option) {
			const auto positional_index = count_completed_positionals<typename Tree::parameters>(words, start, cursor);
			const auto context = make_completion_context(
				command_path, {}, prefix, {}, words, cursor);
			DynamicParameterCompletion<typename Tree::parameters>::for_positional(
				positional_index, context, candidates);
		}
	}
}

template<class Root, class Registry = DefaultGlobalOptions>
void Complete(
	const std::vector<std::string_view>& words,
	std::size_t cursor,
	std::ostream& output) {
	std::vector<std::string> candidates;
	CompleteTree<Root, GlobalParameters<Registry>>(words, cursor, 0, candidates, Root::name.view());
	std::sort(candidates.begin(), candidates.end());
	candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
	for (const auto& candidate : candidates) {
		output << candidate << '\n';
	}
}

inline std::string powershell_quote(std::string_view text) {
	std::string result{"'"};
	for (const char character : text) {
		result.push_back(character);
		if (character == '\'') {
			result.push_back('\'');
		}
	}
	result.push_back('\'');
	return result;
}

inline std::string bash_quote(std::string_view text) {
	std::string result{"'"};
	for (const char character : text) {
		if (character == '\'') {
			result += "'\\''";
		} else {
			result.push_back(character);
		}
	}
	result.push_back('\'');
	return result;
}

inline std::string shell_identifier(std::string_view text) {
	std::string result;
	result.reserve(text.size());
	for (const char character : text) {
		const auto value = static_cast<unsigned char>(character);
		result.push_back((std::isalnum(value) || character == '_') ? character : '_');
	}
	if (result.empty() || std::isdigit(static_cast<unsigned char>(result.front()))) {
		result.insert(result.begin(), '_');
	}
	return result;
}

template<class Root>
void PrintShellIntegration(
	std::ostream& output,
	Shell shell,
	std::string_view executable = Root::name.view()) {
	const std::string command_name(Root::name.view());
	const std::string identifier = shell_identifier(command_name);
	const std::string ps_command = powershell_quote(executable);
	const std::string bash_command = bash_quote(executable);
	switch (shell) {
	case Shell::bash:
		output << "# WinAnd CLI completion for Bash\n"
			<< '_' << identifier << "_complete() {\n"
			<< "\tlocal -a words\n"
			<< "\tlocal cursor=$((COMP_CWORD - 1))\n"
			<< "\twords=(\"${COMP_WORDS[@]:1}\")\n"
			<< "\tmapfile -t COMPREPLY < <(" << bash_command
			<< " __complete \"$cursor\" \"${words[@]}\")\n"
			<< "}\n"
			<< "complete -o default -F _" << identifier << "_complete " << bash_quote(command_name) << "\n";
		break;
	case Shell::zsh:
		output << "#compdef " << command_name << "\n"
			<< '_' << identifier << "() {\n"
			<< "\tlocal -a cli_words candidates\n"
			<< "\tlocal cursor=$((CURRENT - 2))\n"
			<< "\tcli_words=(\"${words[@]:1}\")\n"
			<< "\tcandidates=(\"${(@f)$(" << bash_command
			<< " __complete \"$cursor\" \"${cli_words[@]}\")}\")\n"
			<< "\tcompadd -- \"${candidates[@]}\"\n"
			<< "}\n"
			<< "compdef _" << identifier << ' ' << command_name << "\n";
		break;
	case Shell::powershell:
		output << "# WinAnd CLI completion for PowerShell\n"
			<< "Register-ArgumentCompleter -Native -CommandName " << powershell_quote(command_name) << R"( -ScriptBlock {
	param($wordToComplete, $commandAst, $cursorPosition)
	$tokens = @($commandAst.CommandElements | Select-Object -Skip 1 | ForEach-Object { $_.Extent.Text.Trim([char[]]@('"', "'")) })
	if ($tokens.Count -eq 0) { $tokens = @('') }
	else { $tokens[$tokens.Count - 1] = $wordToComplete }
	$cursor = $tokens.Count - 1
	& )" << ps_command << R"( __complete $cursor @tokens | ForEach-Object {
		[System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', $_)
	}
}
)";
		break;
	}
}

inline bool ParseShell(std::string_view text, Shell& shell) {
	if (text == "bash") { shell = Shell::bash; return true; }
	if (text == "zsh") { shell = Shell::zsh; return true; }
	if (text == "powershell" || text == "pwsh") { shell = Shell::powershell; return true; }
	return false;
}

// -----------------------------------------------------------------------------
// Public entry points
// -----------------------------------------------------------------------------

template<class Root, class Registry = DefaultGlobalOptions>
int RunArguments(
	const std::vector<std::string_view>& arguments,
	std::ostream& standard_output = std::cout,
	std::ostream& standard_error = std::cerr,
	OutputOptions options = {}) {
	Output output(standard_output, standard_error, std::move(options));
	if (!arguments.empty() && arguments.front() == "__complete") {
		if (arguments.size() < 2) {
			return 0;
		}
		std::size_t cursor{};
		const auto cursor_text = arguments[1];
		const auto [end, ec] = std::from_chars(
			cursor_text.data(), cursor_text.data() + cursor_text.size(), cursor);
		if (ec != std::errc{} || end != cursor_text.data() + cursor_text.size()) {
			return 0;
		}
		std::vector<std::string_view> words(arguments.begin() + 2, arguments.end());
		if (cursor > words.size()) {
			return 0;
		}
		Complete<Root, Registry>(words, cursor, standard_output);
		return 0;
	}

	if (!arguments.empty() && arguments.front() == "__completion-script") {
		if (arguments.size() < 2) {
			standard_error << "error: expected a shell name: bash, zsh, or powershell\n";
			return 2;
		}
		Shell shell{};
		if (!ParseShell(arguments[1], shell)) {
			standard_error << "error: unsupported shell '" << arguments[1]
				<< "' (supported: bash, zsh, powershell)\n";
			return 2;
		}
		PrintShellIntegration<Root>(standard_output, shell);
		return 0;
	}

	int result = 0;
	try {
		result = ExecuteTree<Root, TypeList<>, Registry>(
			arguments, {}, Root::name.view(), output);
	} catch (const std::exception& exception) {
		output.ErrorLocalized("cli.error.unhandled_exception",
			"unhandled exception: {message}", { Arg("message", exception.what()) });
		result = 1;
	} catch (...) {
		output.ErrorLocalized("cli.error.unknown_exception", "unhandled non-standard exception");
		result = 1;
	}
	try {
		output.Finish();
	} catch (const std::exception& exception) {
		output.ErrorLocalized("cli.error.finish_failed",
			"failed to finish output: {message}", { Arg("message", exception.what()) });
		result = result == 0 ? 1 : result;
	} catch (...) {
		output.ErrorLocalized("cli.error.finish_failed_unknown", "failed to finish output");
		result = result == 0 ? 1 : result;
	}
	return result != 0 ? result : output.ExitCode();
}

template<class Root, class Registry = DefaultGlobalOptions>
int Run(
	int argc,
	const char* const argv[],
	std::ostream& output = std::cout,
	std::ostream& error_output = std::cerr,
	OutputOptions options = {}) {
	std::vector<std::string_view> arguments;
	if (argc > 1) {
		arguments.reserve(static_cast<std::size_t>(argc - 1));
		for (int i = 1; i < argc; ++i) {
			arguments.emplace_back(argv[i] ? argv[i] : "");
		}
	}
	return RunArguments<Root, Registry>(arguments, output, error_output, std::move(options));
}

#ifdef _WIN32
inline std::string WideToUtf8(std::wstring_view value) {
	if (value.empty()) {
		return {};
	}
	const int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
	if (required <= 0) {
		return {};
	}
	std::string result(static_cast<std::size_t>(required), '\0');
	const int written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		value.data(), static_cast<int>(value.size()), result.data(), required, nullptr, nullptr);
	if (written != required) {
		return {};
	}
	return result;
}


template<class Root, class Registry = DefaultGlobalOptions>
int RunWide(
	int argc,
	const wchar_t* const argv[],
	std::ostream& output = std::cout,
	std::ostream& error_output = std::cerr,
	OutputOptions options = {}) {
	std::vector<std::string> storage;
	storage.reserve(static_cast<std::size_t>(argc > 1 ? argc - 1 : 0));
	for (int i = 1; i < argc; ++i) {
		storage.push_back(WideToUtf8(argv[i] ? argv[i] : L""));
	}
	std::vector<std::string_view> arguments;
	arguments.reserve(storage.size());
	for (const auto& item : storage) {
		arguments.emplace_back(item);
	}
	return RunArguments<Root, Registry>(arguments, output, error_output, std::move(options));
}
#endif

} // namespace winand::cli
