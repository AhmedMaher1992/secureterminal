#pragma once

class QWidget;

namespace st::ui {

/// Text colours for warnings and errors that stay readable in light and dark colour schemes (Phase 12 gallery: fixed
/// dark reds such as #a1260d were hard to read on the dark background). The colour follows the application's colour
/// scheme and is re-applied when it changes.
enum class TextTone {
    Error,    // validation problems, failures
    Caution,  // security warnings (clear-text protocols, agent forwarding)
    Notice    // milder warnings
};
void setTextTone(QWidget* widget, TextTone tone);

/// True when the application currently uses a dark colour scheme (or, when unknown, a dark window colour).
[[nodiscard]] bool darkScheme();

}  // namespace st::ui
