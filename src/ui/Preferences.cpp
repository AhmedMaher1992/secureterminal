#include "ui/Preferences.h"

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

}  // namespace st::ui
