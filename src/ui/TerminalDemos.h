#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace st::ui::demos {

// Scripted terminal content used by the demo menu and the screenshot option.
// Everything here is plain terminal output fed through the engine as if it
// had arrived from a transport, so no SSH connection is involved.

[[nodiscard]] QStringList names();
[[nodiscard]] QString title(const QString& name);
// Returns the bytes for a named demo, or an empty array for unknown names.
[[nodiscard]] QByteArray script(const QString& name);

// Building blocks, also used by the stress and large-output generators.
[[nodiscard]] QByteArray numberedLines(int first, int count);
[[nodiscard]] QByteArray fullScreenFrame(int cols, int rows, int frame);

}  // namespace st::ui::demos
