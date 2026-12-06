#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace st::term {

// Parameters of a CSI sequence. Missing parameters are stored as -1.
struct CsiParams {
    static constexpr int kMaxParams = 32;
    static constexpr int kMaxValue = 65535;

    std::int32_t values[kMaxParams] = {};
    std::uint32_t colonMask = 0;  // bit i set: parameter i was introduced by ':'
    std::uint8_t count = 0;
    char prefix = 0;              // '?', '>', '=', '<' or 0
    char intermediate = 0;        // last intermediate byte (e.g. ' ' or '!' or '$')

    [[nodiscard]] bool has(int i) const noexcept { return i < count && values[i] >= 0; }
    // Value or `def` when missing.
    [[nodiscard]] int get(int i, int def) const noexcept { return has(i) ? values[i] : def; }
    // Value or `def` when missing or zero (count-style parameters).
    [[nodiscard]] int getNonZero(int i, int def) const noexcept {
        return (has(i) && values[i] != 0) ? values[i] : def;
    }
    [[nodiscard]] bool colonAt(int i) const noexcept {
        return i < kMaxParams && ((colonMask >> i) & 1U) != 0;
    }
};

// Receives the semantic events produced by the Parser.
class ParserSink {
public:
    virtual ~ParserSink() = default;

    // A run of printable ASCII bytes (0x20..0x7E).
    virtual void printAscii(const char* text, std::size_t length) = 0;
    virtual void print(char32_t codePoint) = 0;
    virtual void execute(std::uint8_t control) = 0;
    virtual void csi(const CsiParams& params, char finalByte) = 0;
    virtual void esc(std::string_view intermediates, char finalByte) = 0;
    virtual void osc(std::string_view data) = 0;
    virtual void dcs(std::string_view data) { (void)data; }
};

// VT500-series state machine (after Paul Williams) with a streaming UTF-8
// decoder. It holds all partial state between feed() calls, so input may be
// split at any byte boundary. It never allocates unboundedly: OSC/DCS payloads
// are capped, and parameter counts/values are clamped.
class Parser {
public:
    enum class State : std::uint8_t {
        Ground,
        Escape,
        EscapeIntermediate,
        CsiEntry,
        CsiParam,
        CsiIntermediate,
        CsiIgnore,
        OscString,
        DcsString,
        SosPmApcString,
    };

    static constexpr std::size_t kMaxOscLength = 8192;
    static constexpr std::size_t kMaxDcsLength = 8192;

    explicit Parser(ParserSink& sink) : m_sink(sink) {}

    void feed(const std::uint8_t* data, std::size_t length);
    void feed(std::string_view data) {
        feed(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    }
    void reset() noexcept;

    [[nodiscard]] State state() const noexcept { return m_state; }

private:
    void handleByte(std::uint8_t b);
    void groundByte(std::uint8_t b);
    void flushInvalidUtf8();
    void enterEscape() noexcept;
    void clearSequence() noexcept;
    void paramDigit(std::uint8_t b) noexcept;
    void paramSeparator(bool colon) noexcept;
    void finishParams() noexcept;
    void dispatchCsi(char finalByte);
    void endStringState();

    ParserSink& m_sink;
    State m_state = State::Ground;

    // UTF-8 decoder
    std::uint8_t m_utf8Remaining = 0;
    std::uint8_t m_utf8Length = 0;
    char32_t m_utf8Value = 0;

    // Sequence under construction
    CsiParams m_params;
    std::int32_t m_current = 0;
    bool m_currentValid = false;
    bool m_sawSeparator = false;
    std::string m_intermediates;
    std::string m_string;
    bool m_stringOverflow = false;
    State m_stringKind = State::OscString;
};

}  // namespace st::term
