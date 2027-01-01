#include "JsonBuilder.h"

#include <cstdio>
#include <cstring>

namespace Filmmaker {

namespace {

void AppendEscapedTo(std::string& out, const char* data, size_t len) {
	if (!data || len == 0) return;
	size_t runStart = 0;
	for (size_t i = 0; i < len; ++i) {
		const unsigned char c = static_cast<unsigned char>(data[i]);
		const char* esc = nullptr;
		char ubuf[8];
		switch (c) {
		case '\"': esc = "\\\""; break;
		case '\\': esc = "\\\\"; break;
		case '\b': esc = "\\b"; break;
		case '\f': esc = "\\f"; break;
		case '\n': esc = "\\n"; break;
		case '\r': esc = "\\r"; break;
		case '\t': esc = "\\t"; break;
		default:
			if (c < 0x20) {
				std::snprintf(ubuf, sizeof(ubuf), "\\u%04x", (int)c);
				esc = ubuf;
			}
			break;
		}
		if (esc) {
			if (i > runStart) out.append(data + runStart, i - runStart);
			out += esc;
			runStart = i + 1;
		}
	}
	if (len > runStart) out.append(data + runStart, len - runStart);
}

} // namespace

std::string JsonBuilder::Escape(const std::string& s) {
	std::string out;
	out.reserve(s.size() + 8);
	AppendEscapedTo(out, s.data(), s.size());
	return out;
}

void JsonBuilder::HashBytes(const void* data, size_t len) {
	const auto* p = static_cast<const uint8_t*>(data);
	uint64_t h = m_hash;
	for (size_t i = 0; i < len; ++i)
		h = (h ^ p[i]) * 1099511628211ull;
	m_hash = h;
}

void JsonBuilder::AppendEscaped(const char* data, size_t len) {
	AppendEscapedTo(m_out, data, len);
}

void JsonBuilder::Separator() {
	if (m_needComma) {
		if (m_hashOnly) HashByte(',');
		else m_out += ',';
	}
	m_needComma = false;
}

void JsonBuilder::BeginObject() {
	Separator();
	if (m_hashOnly) HashByte('{');
	else m_out += '{';
	m_needComma = false;
}
void JsonBuilder::EndObject() {
	if (m_hashOnly) HashByte('}');
	else m_out += '}';
	m_needComma = true;
}
void JsonBuilder::BeginArray() {
	Separator();
	if (m_hashOnly) HashByte('[');
	else m_out += '[';
	m_needComma = false;
}
void JsonBuilder::EndArray() {
	if (m_hashOnly) HashByte(']');
	else m_out += ']';
	m_needComma = true;
}

void JsonBuilder::Key(const char* name) {
	Separator();
	const size_t len = name ? std::strlen(name) : 0;
	if (m_hashOnly) {
		HashByte('k');
		HashBytes(name, len);
		HashByte(':');
	} else {
		m_out += '\"';
		AppendEscaped(name, len);
		m_out += "\":";
	}
	m_needComma = false;
}

void JsonBuilder::ValueString(const char* s, size_t len) {
	Separator();
	if (m_hashOnly) {
		HashByte('s');
		HashBytes(&len, sizeof(len));
		if (s && len) HashBytes(s, len);
	} else {
		m_out += '\"';
		AppendEscaped(s, len);
		m_out += '\"';
	}
	m_needComma = true;
}

void JsonBuilder::ValueString(const std::string& s) {
	ValueString(s.data(), s.size());
}

void JsonBuilder::ValueInt(int64_t v) {
	Separator();
	if (m_hashOnly) {
		HashByte('i');
		HashBytes(&v, sizeof(v));
	} else {
		char buf[32];
		const int n = std::snprintf(buf, sizeof(buf), "%lld", (long long)v);
		if (n > 0) m_out.append(buf, (size_t)n);
	}
	m_needComma = true;
}

void JsonBuilder::ValueDouble(double v) {
	Separator();
	if (m_hashOnly) {
		double canon = (!(v == v) || v > 1e308 || v < -1e308 || v == 0.0) ? 0.0 : v;
		HashByte('d');
		HashBytes(&canon, sizeof(canon));
	} else {
		char buf[64];
		// %.6g keeps coordinates/angles compact but lossless enough for camera paths,
		// and never emits "nan"/"inf" as bare tokens that would break the JSON.
		if (!(v == v) || v > 1e308 || v < -1e308)
			m_out += '0';
		else {
			const int n = std::snprintf(buf, sizeof(buf), "%.6g", v);
			if (n > 0) m_out.append(buf, (size_t)n);
		}
	}
	m_needComma = true;
}

void JsonBuilder::ValueBool(bool v) {
	Separator();
	if (m_hashOnly) {
		HashByte(v ? 'T' : 'F');
	} else {
		m_out += v ? "true" : "false";
	}
	m_needComma = true;
}

void JsonBuilder::ValueJson(const JsonBuilder& value) {
	Separator();
	if (m_hashOnly) {
		HashByte('j');
		if (value.m_hashOnly) {
			const uint64_t vh = value.m_hash;
			HashBytes(&vh, sizeof(vh));
		} else {
			HashBytes(value.m_out.data(), value.m_out.size());
		}
	} else {
		m_out += value.Str();
	}
	m_needComma = true;
}

void JsonBuilder::StringField(const char* name, const std::string& s) { Key(name); ValueString(s); }
void JsonBuilder::IntField(const char* name, int64_t v) { Key(name); ValueInt(v); }
void JsonBuilder::DoubleField(const char* name, double v) { Key(name); ValueDouble(v); }
void JsonBuilder::BoolField(const char* name, bool v) { Key(name); ValueBool(v); }

} // namespace Filmmaker
