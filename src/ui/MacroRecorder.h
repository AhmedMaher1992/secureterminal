#pragma once

#include <QByteArray>
#include <QString>
#include <string>
#include <vector>

#include "sessions/Model.h"

namespace st::ui {

/// Turns what the user types into one pane into macro steps (no Qt objects, no I/O). Printable input becomes text
/// steps (Enter ends one), recognised keys become key steps. Input typed while the pane shows a password or
/// verification-code prompt (`atSecretPrompt`, the broadcast guard's detection) is never recorded: it is dropped
/// here, before it is stored anywhere, and only counted, so the review can say where a credential step may belong.
class MacroRecorder {
public:
    void typed(const QByteArray& bytes, bool atSecretPrompt);
    void pasted(const QString& text, bool atSecretPrompt);

    /// The steps so far (pending text included).
    [[nodiscard]] std::vector<st::sessions::MacroStep> steps() const;
    /// How many separate inputs (prompt answers) were left out because a secret prompt was showing.
    [[nodiscard]] int skippedSecretInputs() const noexcept { return m_skipped; }
    /// Key sequences that have no key name (left out; for the review).
    [[nodiscard]] int unknownKeys() const noexcept { return m_unknown; }
    /// The recording reached kMaxMacroSteps; later input was not recorded.
    [[nodiscard]] bool full() const noexcept { return m_full; }

private:
    void flushText(bool enter);
    void key(const std::string& name);
    void push(st::sessions::MacroStep step);

    std::vector<st::sessions::MacroStep> m_steps;
    std::string m_text;  // printable input not yet ended by Enter
    int m_skipped = 0;
    bool m_inSecret = false;  // the previous input was dropped at a secret prompt (counts one answer, not each key)
    int m_unknown = 0;
    bool m_full = false;
};

}  // namespace st::ui
