#pragma once

// Minimal JSON DOM used for the small data files in this project (materials, light and
// glass-wall configs). It is intentionally limited to what those files need: objects,
// arrays, strings, numbers, booleans and null.

#include <cctype>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace Json
{
struct Value
{
	enum Type { Null, Bool, Number, String, Array, Object } type = Null;
	bool b = false;
	double n = 0.0;
	std::string s;
	std::vector<Value> a;
	std::map<std::string, Value> o;

	const Value* get(const char* key) const
	{
		if (type != Object) return nullptr;
		auto it = o.find(key);
		return it == o.end() ? nullptr : &it->second;
	}
	double num(const char* key, double def) const
	{
		const Value* v = get(key);
		return (v && v->type == Number) ? v->n : def;
	}
	bool boolean(const char* key, bool def) const
	{
		const Value* v = get(key);
		return (v && v->type == Bool) ? v->b : def;
	}
	std::string str(const char* key) const
	{
		const Value* v = get(key);
		return (v && v->type == String) ? v->s : std::string();
	}
};

class Parser
{
  public:
	explicit Parser(const std::string& text) : p(text.c_str()), end(text.c_str() + text.size()) {}

	bool parse(Value& out)
	{
		return value(out);
	}

  private:
	const char* p;
	const char* end;

	void ws()
	{
		while (p < end && std::isspace(static_cast<unsigned char>(*p))) ++p;
	}

	bool lit(const char* word)
	{
		size_t len = std::char_traits<char>::length(word);
		if (static_cast<size_t>(end - p) >= len && std::string(p, len) == word)
		{
			p += len;
			return true;
		}
		return false;
	}

	static void appendUtf8(std::string& out, unsigned cp)
	{
		if (cp < 0x80) out += static_cast<char>(cp);
		else if (cp < 0x800)
		{
			out += static_cast<char>(0xC0 | (cp >> 6));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		}
		else if (cp < 0x10000)
		{
			out += static_cast<char>(0xE0 | (cp >> 12));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		}
		else
		{
			out += static_cast<char>(0xF0 | (cp >> 18));
			out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
			out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (cp & 0x3F));
		}
	}

	bool string(std::string& out)
	{
		if (p >= end || *p != '"') return false;
		++p;
		while (p < end && *p != '"')
		{
			if (*p == '\\' && p + 1 < end)
			{
				++p;
				switch (*p)
				{
				case 'n': out += '\n'; break;
				case 't': out += '\t'; break;
				case 'r': out += '\r'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'u':
				{
					if (end - p < 5) return false;
					unsigned cp = static_cast<unsigned>(std::strtoul(std::string(p + 1, 4).c_str(), nullptr, 16));
					p += 4;
					if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 7 && p[1] == '\\' && p[2] == 'u')
					{
						unsigned lo = static_cast<unsigned>(std::strtoul(std::string(p + 3, 4).c_str(), nullptr, 16));
						cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
						p += 6;
					}
					appendUtf8(out, cp);
					break;
				}
				default: out += *p; break;
				}
				++p;
			}
			else
			{
				out += *p++;
			}
		}
		if (p >= end) return false;
		++p;
		return true;
	}

	bool value(Value& v)
	{
		ws();
		if (p >= end) return false;
		if (*p == '{')
		{
			++p;
			v.type = Value::Object;
			ws();
			if (p < end && *p == '}') { ++p; return true; }
			while (true)
			{
				ws();
				std::string key;
				if (!string(key)) return false;
				ws();
				if (p >= end || *p != ':') return false;
				++p;
				if (!value(v.o[key])) return false;
				ws();
				if (p < end && *p == ',') { ++p; continue; }
				if (p < end && *p == '}') { ++p; return true; }
				return false;
			}
		}
		if (*p == '[')
		{
			++p;
			v.type = Value::Array;
			ws();
			if (p < end && *p == ']') { ++p; return true; }
			while (true)
			{
				v.a.emplace_back();
				if (!value(v.a.back())) return false;
				ws();
				if (p < end && *p == ',') { ++p; continue; }
				if (p < end && *p == ']') { ++p; return true; }
				return false;
			}
		}
		if (*p == '"')
		{
			v.type = Value::String;
			return string(v.s);
		}
		if (lit("true")) { v.type = Value::Bool; v.b = true; return true; }
		if (lit("false")) { v.type = Value::Bool; v.b = false; return true; }
		if (lit("null")) { v.type = Value::Null; return true; }
		char* numEnd = nullptr;
		v.n = std::strtod(p, &numEnd);
		if (numEnd == p) return false;
		v.type = Value::Number;
		p = numEnd;
		return true;
	}
};
} // namespace Json
