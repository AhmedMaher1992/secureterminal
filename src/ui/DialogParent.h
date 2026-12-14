#pragma once

#include <functional>

class QWidget;

namespace st::ui {

/// The window a dialog opens over, asked at the moment the dialog opens: a pane or an SFTP browser may have moved to
/// another window since its connection started, and the first window may be gone (Phase 15).
using DialogParent = std::function<QWidget*()>;

}  // namespace st::ui
