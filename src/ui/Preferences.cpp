#include "ui/Preferences.h"

#include <algorithm>

namespace st::ui {

Preferences& Preferences::instance() {
    static Preferences preferences;
    return preferences;
}

void Preferences::setConfirmMultilinePaste(bool on) {
    if (m_confirmMultilinePaste == on) return;
    m_confirmMultilinePaste = on;
    emit changed();
}

void Preferences::setDownloadFolder(const QString& folder) {
    if (m_downloadFolder == folder) return;
    m_downloadFolder = folder;
    emit changed();
}

void Preferences::setTerminalPadding(int pixels) {
    pixels = std::clamp(pixels, 0, kMaxTerminalPadding);
    if (m_terminalPadding == pixels) return;
    m_terminalPadding = pixels;
    emit changed();
}

}  // namespace st::ui
