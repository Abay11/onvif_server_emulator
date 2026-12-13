#include "ItemFilter.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace osrv::event
{
namespace
{
using Tree = boost::property_tree::ptree;
using Predicate = std::function<bool(const Tree&)>;

class Parser
{
public:
	Parser(std::string_view input, const std::map<std::string, std::string>& namespaces)
		: input_(input), namespaces_(namespaces) {}

	Predicate Parse()
	{
		auto predicate = Or(false, 0);
		Space();
		if (!input_.empty())
			Invalid();
		return predicate;
	}

private:
	static void Invalid()
	{
		throw std::invalid_argument("Invalid ONVIF ItemFilter expression");
	}

	void Space()
	{
		const auto first = input_.find_first_not_of(" \t\r\n");
		input_.remove_prefix(first == std::string_view::npos ? input_.size() : first);
	}

	bool Symbol(std::string_view token)
	{
		Space();
		if (!input_.starts_with(token))
			return false;
		input_.remove_prefix(token.size());
		return true;
	}

	static bool NameChar(unsigned char ch)
	{
		return std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.' || ch == ':' || ch >= 128;
	}

	bool Word(std::string_view token)
	{
		Space();
		if (!input_.starts_with(token) || (input_.size() > token.size() && NameChar(input_[token.size()])))
			return false;
		input_.remove_prefix(token.size());
		return true;
	}

	void Expect(std::string_view token)
	{
		if (!Symbol(token))
			Invalid();
	}

	Predicate Or(bool attribute, unsigned depth)
	{
		std::vector<Predicate> terms;
		terms.push_back(And(attribute, depth));
		while (Word("or"))
			terms.push_back(And(attribute, depth));
		if (terms.size() == 1)
			return std::move(terms.front());
		return [terms = std::move(terms)](const Tree& node) {
			return std::ranges::any_of(terms, [&](const auto& test) { return test(node); });
		};
	}

	Predicate And(bool attribute, unsigned depth)
	{
		std::vector<Predicate> terms;
		terms.push_back(Atom(attribute, depth));
		while (Word("and"))
			terms.push_back(Atom(attribute, depth));
		if (terms.size() == 1)
			return std::move(terms.front());
		return [terms = std::move(terms)](const Tree& node) {
			return std::ranges::all_of(terms, [&](const auto& test) { return test(node); });
		};
	}

	Predicate Atom(bool attribute, unsigned depth)
	{
		if (depth >= 32)
			Invalid();
		const bool negate = Word("not");
		if (negate || Symbol("("))
		{
			if (negate)
				Expect("(");
			auto test = Or(attribute, depth + 1);
			Expect(")");
			if (!negate)
				return test;
			return [test = std::move(test)](const Tree& node) { return !test(node); };
		}
		return attribute ? Comparison() : Presence(depth);
	}

	Predicate Comparison()
	{
		Expect("@");
		std::string name;
		if (Word("Name"))
			name = "<xmlattr>.Name";
		else if (Word("Value"))
			name = "<xmlattr>.Value";
		else
			Invalid();
		Expect("=");
		Space();
		if (input_.empty() || (input_.front() != '\'' && input_.front() != '"'))
			Invalid();
		const auto end = input_.find(input_.front(), 1);
		if (end == std::string_view::npos)
			Invalid();
		std::string value(input_.substr(1, end - 1));
		input_.remove_prefix(end + 1);
		return [name = std::move(name), value = std::move(value)](const Tree& item) {
			const auto text = item.get_child_optional(name);
			return text && text->data() == value;
		};
	}

	Predicate Presence(unsigned depth)
	{
		if (!Word("boolean"))
			Invalid();
		Expect("(");
		Expect("//");
		Space();
		const auto nameEnd = std::ranges::find_if_not(input_, NameChar);
		const auto length = static_cast<std::size_t>(nameEnd - input_.begin());
		auto name = input_.substr(0, length);
		input_.remove_prefix(length);
		const auto colon = name.find(':');
		if (colon != std::string_view::npos)
		{
			const auto prefix = namespaces_.find(std::string(name.substr(0, colon)));
			if (colon == 0 || prefix == namespaces_.end() || prefix->second != "http://www.onvif.org/ver10/schema")
				Invalid();
			name.remove_prefix(colon + 1);
		}
		if (name != "SimpleItem" && name != "ElementItem")
			Invalid();
		Expect("[");
		auto match = Or(true, depth + 1);
		Expect("]");
		Expect(")");
		return [kind = "tt:" + std::string(name), match = std::move(match)](const Tree& message) {
			for (const auto& [group, items] : message)
				if (group == "tt:Source" || group == "tt:Key" || group == "tt:Data")
					for (const auto& [type, item] : items)
						if (type == kind && match(item))
							return true;
			return false;
		};
	}

	std::string_view input_;
	const std::map<std::string, std::string>& namespaces_;
};
}

ContentPredicate ParseItemFilter(std::string_view expression, const std::map<std::string, std::string>& namespaces)
{
	if (expression.size() > 4096)
		throw std::invalid_argument("ItemFilter expression exceeds 4096 bytes");
	auto test = Parser(expression, namespaces).Parse();
	return [test = std::move(test)](const NotificationMessage& message) {
		const auto xml = serialize_notification(message);
		return test(xml.get_child("wsnt:Message.tt:Message"));
	};
}
}
