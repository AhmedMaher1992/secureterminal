#pragma once

// Secret-prompt guard (Phase 5 heuristic, Phase 11 sticky state). Standard C++ only.
//
// `looksLikeSecretPrompt` decides from the cursor line whether a pane appears to be asking for a password, passphrase,
// PIN or one-time code. `SecretInput` keeps that decision for the whole answer: once a pane was seen at such a prompt,
// everything typed or pasted into it counts as secret until Enter, Ctrl+C or Ctrl+D reached the pane, whatever the
// server echoes meanwhile (asterisks, nothing, or the prompt again). Broadcast input and the macro recorder use it.
// It is a heuristic: docs/productivity/broadcast.md lists what is and is not recognised.

#include <string_view>

namespace st::terminal {

/// True when the text of the cursor line (as shown, any case, surrounding blanks ignored) looks like a prompt for a
/// secret. Bounded: only the last 256 characters of the line are examined.
[[nodiscard]] bool looksLikeSecretPrompt(std::string_view cursorLine);

/// True when `input` (bytes as sent to a pane) ends a secret answer: CR, LF, Ctrl+C (0x03), Ctrl+D (0x04), or the
/// keypad Enter of application keypad mode (ESC O M).
[[nodiscard]] bool endsSecretAnswer(std::string_view input);

/// The per-pane state of the guard.
class SecretInput {
public:
    /// Called before input goes to the pane. `atPromptNow`: looksLikeSecretPrompt() of the current cursor line.
    /// Returns whether this input is secret (it is from the moment a prompt was seen until the answer ends).
    bool check(bool atPromptNow) noexcept {
        if (atPromptNow) m_secret = true;
        return m_secret;
    }
    /// Called with input that reached the pane: an Enter, Ctrl+C or Ctrl+D in it ends the secret answer.
    void sent(std::string_view input) noexcept {
        if (m_secret && endsSecretAnswer(input)) m_secret = false;
    }
    [[nodiscard]] bool secret() const noexcept { return m_secret; }
    void reset() noexcept { m_secret = false; }

private:
    bool m_secret = false;
};

}  // namespace st::terminal
