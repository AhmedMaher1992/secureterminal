#pragma once

#include <QSize>

class QWidget;

namespace st::ui {

/// Keyboard rules for every dialog (Phase 12, found by test_dialog_checks): Tab must move to the next control.
/// * multi-line text fields pass Tab on (a Tab character cannot be typed in a notes or details field; rc1 inserted one
///   and kept the focus, so Save and Cancel could not be reached and Esc then asked to discard the "change");
/// * tables, lists and trees leave cell-to-cell movement to the arrow keys instead of taking Tab.
/// * every control in a form row whose field is a layout or a container (a line edit with a Browse button, a combo with
///   a spin box) gets the row's label as its accessible name; Qt only names a field that is the label's buddy.
/// * a dialog larger than the screen area it opens on is made smaller (not below its minimum size) and moved onto it.
void applyDialogKeyboardRules(QWidget* root);
/// The size a window of `size` (minimum `minimum`) gets on a screen area `available` (frame margins included in
/// `frame`): unchanged when it fits, else shrunk to the area, never below the minimum. Pure, for tests.
[[nodiscard]] QSize fittedSize(QSize size, QSize minimum, QSize available, QSize frame);
void fitToScreen(QWidget* window);
void nameFormFields(QWidget* root);

/// Applies the rules to every dialog when it is shown. Idempotent; MainWindow installs it.
void installDialogKeyboardRules();

}  // namespace st::ui
