#pragma once

// Tiny JSON string builder used to hand the demo list to the Panorama UI as a
// single attribute string. Intentionally minimal — only objects, arrays,
// strings and integers, which is all the demo payload needs.

#include <string>
#include <cstdint>

namespace Filmmaker {

class JsonBuilder {
public:
	enum class Mode { Text, HashOnly };

	explicit JsonBuilder(Mode mode = Mode::Text) : m_hashOnly(mode == Mode::HashOnly) {}

	void Reserve(size_t bytes) { if (!m_hashOnly) m_out.reserve(bytes); }

	void BeginObject();
	void EndObject();
	void BeginArray();
	void EndArray();

	// Key for the next value inside an object.
	void Key(const char* name);

	void ValueString(const std::string& s);
	void ValueString(const char* s, size_t len);
	void ValueInt(int64_t v);
	void ValueDouble(double v);
	void ValueBool(bool v);
	void ValueJson(const JsonBuilder& value); // a completed object or array

	// Convenience: key + value in one call.
	void StringField(const char* name, const std::string& s);
	void IntField(const char* name, int64_t v);
	void DoubleField(const char* name, double v);
	void BoolField(const char* name, bool v);

	const std::string& Str() const { return m_out; }
	// 64-bit FNV-1a fingerprint of the emitted structure/values (populated in Mode::HashOnly).
	uint64_t Hash() const { return m_hash; }

	static std::string Escape(const std::string& s);

private:
	void Separator();
	void AppendEscaped(const char* data, size_t len);
	void HashByte(uint8_t b) { m_hash = (m_hash ^ b) * 1099511628211ull; }
	void HashBytes(const void* data, size_t len);

	std::string m_out;
	uint64_t m_hash = 14695981039346656037ull;
	bool m_needComma = false;
	bool m_hashOnly = false;
};

} // namespace Filmmaker
