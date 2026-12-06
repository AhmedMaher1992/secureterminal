#pragma once

#include <QKeyEvent>
#include <QMouseEvent>
#include <string>

#include "terminal/core/Input.h"

namespace st::ui {

// Translates Qt key events into engine KeyEvents / encoded bytes. This is the
// only place that knows about Qt::Key values; the encoding itself lives in the
// engine (terminal/core/Input.h) and depends on terminal modes.
[[nodiscard]] std::uint8_t toModifiers(Qt::KeyboardModifiers modifiers) noexcept;

// Returns the encoded bytes for a key press, or an empty string when the event
// has no terminal encoding (pure modifiers, unmapped keys).
[[nodiscard]] std::string encodeQtKey(const QKeyEvent& event, const st::term::InputModes& modes);

}  // namespace st::ui
