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
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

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

template<FixedString Text>
struct Description {};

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
};

template<class NameSet, class... Policies>
struct Flag {
	using value_type = bool;
	using names = NameSet;
	using policies = TypeList<Policies...>;
	static_assert(CountCompletionPolicies<policies>::value == 0,
		"A flag does not consume a value and cannot declare CompleteWith.");

	bool value{};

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
	if (text == "-h" || text == "--help" || text == "--" || text.size() < 2 || text.front() != '-') {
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

template<FixedString NameSpec, auto Handler, FixedString Help = "">
struct Command {
	static constexpr auto name_spec = NameSpec;
	static constexpr auto name = canonical_command_name<NameSpec>();
	static constexpr auto help = Help;
	static constexpr auto handler = Handler;

	static_assert(valid_command_name_spec<NameSpec>(), "Command names must be unique, nonempty names without whitespace or a leading '-'.");

	using function_traits = FunctionTraits<decltype(Handler)>;
	using result_type = typename function_traits::result_type;
	using parameters = typename function_traits::arguments;
	using promotable_parameters = PromotableParameters<parameters>;
	using before_subcommand_parameters = BeforeSubcommandParameters<promotable_parameters>;

	static_assert(UniqueParameterNamesInList<parameters>::value,
		"A command cannot declare two parameters with the same option alias.");
	static_assert(ValidParameterList<parameters>::value,
		"Every option and flag must declare at least one valid alias; -h and --help are reserved.");
	static_assert(ValidRestLayout<parameters>::value,
		"A Rest parameter must be the final positional parameter in its command signature.");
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
};

template<FixedString Text>
struct DescriptionInfo<Description<Text>> {
	static constexpr bool exists = true;
	static constexpr auto text = Text;
};

template<class List>
struct FindDescription;

template<>
struct FindDescription<TypeList<>> {
	static constexpr bool exists = false;
	static constexpr std::string_view value{};
};

template<class Head, class... Tail>
struct FindDescription<TypeList<Head, Tail...>> {
private:
	using tail = FindDescription<TypeList<Tail...>>;

public:
	static constexpr bool exists = DescriptionInfo<Head>::exists || tail::exists;
	static constexpr std::string_view value = [] {
		if constexpr (DescriptionInfo<Head>::exists) {
			return DescriptionInfo<Head>::text.view();
		} else {
			return tail::value;
		}
	}();
};

template<class Parameter>
void print_parameter(std::ostream& output, bool group_context = false) {
	output << "  ";
	if constexpr (is_option_v<Parameter> || is_flag_v<Parameter>) {
		NamesPrinter<typename Parameter::names>::print(output);
		if constexpr (is_option_v<Parameter>) {
			using value_type = typename Parameter::value_type;
			if constexpr (is_std_vector_v<value_type>) {
				output << " <" << value_type_hint<typename IsStdVector<value_type>::value_type>() << "...>";
			} else if constexpr (is_std_optional_v<value_type>) {
				output << " <" << value_type_hint<typename IsStdOptional<value_type>::value_type>() << ">";
			} else {
				output << " <" << value_type_hint<value_type>() << ">";
			}
		}
	} else if constexpr (is_positional_v<Parameter>) {
		output << '<' << Parameter::name.view() << '>';
	} else if constexpr (is_rest_v<Parameter>) {
		output << '<' << Parameter::name.view() << "...>";
	}
	if constexpr (is_required_v<Parameter>) {
		output << " (required)";
	}
	using description = FindDescription<typename PolicyList<Parameter>::type>;
	if constexpr (description::exists) {
		output << "\n      " << description::value;
	}
	if (group_context && is_named_parameter_v<Parameter>) {
		if constexpr (ParameterInfo<Parameter>::before_subcommand) {
			output << " [before or after subcommand]";
		} else {
			output << " [after subcommand]";
		}
	}
	if (group_context && (is_positional_v<Parameter> || is_rest_v<Parameter>)) {
		output << " [supplied in the selected command's argument position]";
	}
	output << '\n';
}

template<class List>
struct ParameterPrinter;

template<class... Parameters>
struct ParameterPrinter<TypeList<Parameters...>> {
	static void print(std::ostream& output, bool group_context = false) {
		(print_parameter<Parameters>(output, group_context), ...);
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
void print_child_help_line(std::ostream& output) {
	output << "  " << Child::name.view();
	CommandAliasPrinter<Child::name_spec>::print(output);
	if constexpr (!is_group_v<Child>) {
		if constexpr (Child::help.view().size() > 0) {
			output << "  " << Child::help.view();
		}
	}
	output << '\n';
}

template<class... Children>
struct ChildHelpPrinter<TypeList<Children...>> {
	static void print(std::ostream& output) {
		(print_child_help_line<Children>(output), ...);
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

template<class Tree>
void PrintHelp(std::ostream& output, std::string_view path = {}) {
	if (path.empty()) {
		path = Tree::name.view();
	}
	if constexpr (is_group_v<Tree>) {
		output << "Usage: " << path << " [shared parameters] <command> [arguments]\n\n";
		using promoted = typename Tree::promoted_parameters;
		if constexpr (!std::is_same_v<promoted, TypeList<>>) {
			output << "Shared parameters:\n";
			ParameterPrinter<promoted>::print(output, true);
			output << '\n';
		}
		output << "Commands:\n";
		ChildHelpPrinter<typename Tree::children>::print(output);
	} else {
		output << "Usage: " << path;
		CommandUsagePrinter<typename Tree::parameters>::print(output);
		output << "\n\n";
		if constexpr (!std::is_same_v<typename Tree::parameters, TypeList<>>) {
			output << "Parameters:\n";
			ParameterPrinter<typename Tree::parameters>::print(output);
		}
		if constexpr (Tree::help.view().size() > 0) {
			output << '\n' << Tree::help.view() << '\n';
		}
	}
	output << "\nOptions:\n  -h, --help  Show this help message\n";
}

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
					if constexpr (!is_std_vector_v<typename parameter_type::value_type>) {
						error = "option '" + std::string(name) + "' was specified more than once";
						return OptionParseState::failed;
					}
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

template<class NameSet>
struct FirstName;

template<FixedString First, FixedString... Rest>
struct FirstName<Names<First, Rest...>> {
	static constexpr auto value = First;
};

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

template<class Tree, class InheritedOptions = TypeList<>>
int ExecuteTree(
	const std::vector<std::string_view>& arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	std::ostream& output,
	std::ostream& error_output);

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

template<class CommandType>
int ExecuteCommand(
	const std::vector<std::string_view>& arguments,
	std::string_view path,
	std::ostream& output,
	std::ostream& error_output) {
	using parameters = typename CommandType::parameters;
	using parser = ParameterListParser<parameters>;
	using tuple_type = typename parser::tuple_type;

	tuple_type values{};
	std::array<bool, std::tuple_size_v<tuple_type>> seen{};
	initialize_defaults(values, std::make_index_sequence<std::tuple_size_v<tuple_type>>{});

	bool positional_only = false;
	std::size_t positional_index = 0;
	std::string parse_error;

	for (std::size_t i = 0; i < arguments.size(); ++i) {
		const auto token = arguments[i];
		if (!positional_only && (token == "--help" || token == "-h")) {
			PrintHelp<CommandType>(output, path);
			return 0;
		}
		if (!positional_only && token == "--") {
			positional_only = true;
			continue;
		}
		if (!positional_only && starts_with_option(token) && !looks_like_negative_number(token)) {
			const auto [name, ignored_inline_value] = split_option(token);
			(void)ignored_inline_value;
			const int state = parser::parse_token(token, i, arguments, values, seen, parse_error);
			if (state < 0) {
				error_output << "error: " << parse_error << "\n\n";
				PrintHelp<CommandType>(error_output, path);
				return 2;
			}
			if (state > 0) {
				continue;
			}
			std::vector<std::string> candidates;
			ParameterNameCollector<parameters>::append(candidates);
			candidates.emplace_back("-h");
			candidates.emplace_back("--help");
			const auto suggestion = closest_suggestion(name, candidates);
			error_output << "error: unknown option '" << name << "'";
			if (!suggestion.empty()) {
				error_output << ". Did you mean '" << suggestion << "'?";
			}
			error_output << "\n\n";
			PrintHelp<CommandType>(error_output, path);
			return 2;
		}

		const int assigned = parser::assign_positional(positional_index, token, positional_only, values, seen, parse_error);
		if (assigned == 0) {
			error_output << "error: unexpected argument '" << token << "'\n\n";
			PrintHelp<CommandType>(error_output, path);
			return 2;
		}
		if (assigned < 0) {
			error_output << "error: " << parse_error << "\n\n";
			PrintHelp<CommandType>(error_output, path);
			return 2;
		}
		if (assigned == 1) {
			++positional_index;
		}
	}

	if (!parser::validate(values, seen, parse_error)) {
		error_output << "error: " << parse_error << "\n\n";
		PrintHelp<CommandType>(error_output, path);
		return 2;
	}

	if constexpr (std::is_void_v<typename CommandType::result_type>) {
		std::apply(CommandType::handler, values);
		return 0;
	} else if constexpr (std::convertible_to<typename CommandType::result_type, int>) {
		return static_cast<int>(std::apply(CommandType::handler, values));
	} else {
		static_assert(std::convertible_to<typename CommandType::result_type, int>,
			"A CLI handler must return void or a type convertible to int.");
		return 1;
	}
}

// -----------------------------------------------------------------------------
// Recursive command dispatch
// -----------------------------------------------------------------------------

template<class Child, class NextInherited>
int ExecuteSelectedChild(
	const std::vector<std::string_view>& remaining_arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	std::ostream& output,
	std::ostream& error_output) {
	if constexpr (is_group_v<Child>) {
		return ExecuteTree<Child, NextInherited>(
			remaining_arguments, inherited_tokens, path, output, error_output);
	} else {
		std::vector<std::string_view> all_arguments;
		all_arguments.reserve(inherited_tokens.size() + remaining_arguments.size());
		all_arguments.insert(all_arguments.end(), inherited_tokens.begin(), inherited_tokens.end());
		all_arguments.insert(all_arguments.end(), remaining_arguments.begin(), remaining_arguments.end());
		return ExecuteCommand<Child>(all_arguments, path, output, error_output);
	}
}

template<class GroupType, class NextInherited, std::size_t I = 0, class... Children>
int DispatchChild(
	TypeList<Children...>,
	std::string_view child_name,
	const std::vector<std::string_view>& remaining_arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	std::ostream& output,
	std::ostream& error_output) {
	if constexpr (I >= sizeof...(Children)) {
		std::vector<std::string> candidates;
		append_child_names(TypeList<Children...>{}, candidates);
		const auto suggestion = closest_suggestion(child_name, candidates);
		error_output << "error: unknown command '" << child_name << "'";
		if (!suggestion.empty()) {
			error_output << ". Did you mean '" << suggestion << "'?";
		}
		error_output << "\n\n";
		PrintHelp<GroupType>(error_output, path);
		return 2;
	} else {
		using child_type = std::tuple_element_t<I, std::tuple<Children...>>;
		if (matches_child_name<child_type>(child_name)) {
			const std::string child_path = std::string(path) + " " + std::string(child_type::name.view());
			return ExecuteSelectedChild<child_type, NextInherited>(
				remaining_arguments, inherited_tokens, child_path, output, error_output);
		}
		return DispatchChild<GroupType, NextInherited, I + 1>(
			TypeList<Children...>{}, child_name, remaining_arguments, inherited_tokens,
			path, output, error_output);
	}
}

template<class Tree, class InheritedOptions>
int ExecuteTree(
	const std::vector<std::string_view>& arguments,
	const std::vector<std::string_view>& inherited_tokens,
	std::string_view path,
	std::ostream& output,
	std::ostream& error_output) {
	if constexpr (!is_group_v<Tree>) {
		std::vector<std::string_view> all_arguments;
		all_arguments.reserve(inherited_tokens.size() + arguments.size());
		all_arguments.insert(all_arguments.end(), inherited_tokens.begin(), inherited_tokens.end());
		all_arguments.insert(all_arguments.end(), arguments.begin(), arguments.end());
		return ExecuteCommand<Tree>(all_arguments, path, output, error_output);
	} else {
		using allowed_before = typename ConcatUnique<
			InheritedOptions,
			typename Tree::before_subcommand_parameters>::type;

		std::vector<std::string_view> local_promoted_tokens;
		for (std::size_t i = 0; i < arguments.size(); ++i) {
			const auto token = arguments[i];

			if (token == "--help" || token == "-h") {
				PrintHelp<Tree>(output, path);
				return 0;
			}

			if (starts_with_option(token)) {
				const std::size_t previous_index = i;
				std::string scan_error;
				const int consumed = BeforeOptionScanner<allowed_before>::consume(
					token, arguments, i, scan_error);
				if (consumed < 0) {
					error_output << "error: " << scan_error << "\n\n";
					PrintHelp<Tree>(error_output, path);
					return 2;
				}
				if (consumed == 0) {
					const auto [name, ignored] = split_option(token);
					(void)ignored;
					std::vector<std::string> candidates;
					ParameterNameCollector<typename Tree::promoted_parameters>::append(candidates);
					const auto suggestion = closest_suggestion(name, candidates);
					error_output << "error: option '" << name
						<< "' is not available before this subcommand";
					if (!suggestion.empty() && suggestion != name) {
						error_output << ". Did you mean '" << suggestion << "'?";
					}
					error_output << "\n\n";
					PrintHelp<Tree>(error_output, path);
					return 2;
				}
				local_promoted_tokens.push_back(token);
				if (i > previous_index) {
					local_promoted_tokens.push_back(arguments[i]);
				}
				continue;
			}

			if (token == "--") {
				error_output << "error: expected a subcommand before '--'\n\n";
				PrintHelp<Tree>(error_output, path);
				return 2;
			}

			std::vector<std::string_view> promoted_tokens;
			promoted_tokens.reserve(inherited_tokens.size() + local_promoted_tokens.size());
			promoted_tokens.insert(promoted_tokens.end(), inherited_tokens.begin(), inherited_tokens.end());
			promoted_tokens.insert(promoted_tokens.end(), local_promoted_tokens.begin(), local_promoted_tokens.end());

			std::vector<std::string_view> remaining_arguments(
				arguments.begin() + static_cast<std::ptrdiff_t>(i + 1), arguments.end());
			return DispatchChild<Tree, allowed_before>(
				typename Tree::children{}, token, remaining_arguments,
				promoted_tokens, path, output, error_output);
		}

		PrintHelp<Tree>(output, path);
		return 0;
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
		bool matched = false;
		(( [&] {
			if (!matched && parameter_matches_name<Parameters>(name)) {
				matched = true;
				takes_value = is_option_v<Parameters>;
			}
		}()), ...);
		return matched;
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

	static bool for_positional(
		std::size_t positional_index,
		const CompletionContext& context,
		std::vector<std::string>& candidates) {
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
		if (complete_inline_value<typename Tree::parameters>(words, cursor, command_path, candidates)) {
			return;
		}
		if (complete_pending_value<typename Tree::parameters>(words, start, cursor, command_path, candidates)) {
			return;
		}
		const auto command_words_begin = words.begin() + static_cast<std::ptrdiff_t>(std::min(start, words.size()));
		const auto command_words_end = words.begin() + static_cast<std::ptrdiff_t>(std::min(cursor, words.size()));
		const bool positional_only = std::find(command_words_begin, command_words_end, "--") != command_words_end;
		const bool prefix_is_option = starts_with_option(prefix) &&
			!looks_like_negative_number(prefix) && prefix != "--";
		if (!positional_only && (prefix.empty() || prefix_is_option)) {
			std::vector<std::string> parameter_candidates;
			ParameterNameCollector<typename Tree::parameters>::append(parameter_candidates);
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

template<class Root>
void Complete(
	const std::vector<std::string_view>& words,
	std::size_t cursor,
	std::ostream& output) {
	std::vector<std::string> candidates;
	CompleteTree<Root>(words, cursor, 0, candidates, Root::name.view());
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

template<class Root>
int RunArguments(
	const std::vector<std::string_view>& arguments,
	std::ostream& output = std::cout,
	std::ostream& error_output = std::cerr) {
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
		Complete<Root>(words, cursor, output);
		return 0;
	}

	if (!arguments.empty() && arguments.front() == "__completion-script") {
		if (arguments.size() < 2) {
			error_output << "error: expected a shell name: bash, zsh, or powershell\n";
			return 2;
		}
		Shell shell{};
		if (!ParseShell(arguments[1], shell)) {
			error_output << "error: unsupported shell '" << arguments[1]
				<< "' (supported: bash, zsh, powershell)\n";
			return 2;
		}
		PrintShellIntegration<Root>(output, shell);
		return 0;
	}

	return ExecuteTree<Root, TypeList<>>(
		arguments, {}, Root::name.view(), output, error_output);
}

template<class Root>
int Run(
	int argc,
	const char* const argv[],
	std::ostream& output = std::cout,
	std::ostream& error_output = std::cerr) {
	std::vector<std::string_view> arguments;
	if (argc > 1) {
		arguments.reserve(static_cast<std::size_t>(argc - 1));
		for (int i = 1; i < argc; ++i) {
			arguments.emplace_back(argv[i] ? argv[i] : "");
		}
	}
	return RunArguments<Root>(arguments, output, error_output);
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


template<class Root>
int RunWide(
	int argc,
	const wchar_t* const argv[],
	std::ostream& output = std::cout,
	std::ostream& error_output = std::cerr) {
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
	return RunArguments<Root>(arguments, output, error_output);
}
#endif

} // namespace winand::cli
