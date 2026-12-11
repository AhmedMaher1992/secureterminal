#pragma once

#include <optional>
#include <string>

#include "platform/windows/WinError.h"

namespace st::platform::win {

/// The program Windows opens plain text files (".txt") with, e.g. Notepad or the user's own text editor; nullopt when
/// there is none. Used as the default editor for remote files: the edited file's own extension is never used to pick a
/// program, so a remote "deploy.bat" or "tool.exe" is opened in a text editor, never run.
[[nodiscard]] std::optional<std::wstring> defaultTextEditor();

/// The command line CreateProcessW gets: the program in quotes, then the file as exactly one argument (in quotes).
/// nullopt when the path cannot be passed safely as one argument (a double quote, a control character).
[[nodiscard]] std::optional<std::wstring> editorCommandLine(const std::wstring& program, const std::wstring& file);

/// True for an existing file whose fully qualified path (drive or UNC) ends in ".exe" (Phase 13). Anything else, in
/// particular a .bat or .cmd (CreateProcessW would hand it to cmd.exe), is refused by launchEditor.
[[nodiscard]] bool isLaunchableProgram(const std::wstring& program);

/// Starts `program` (an existing .exe, full path) with `file` as its single argument. CreateProcessW with an explicit
/// application name: no shell, no file associations, no search path; the program's own working folder is the file's
/// folder. Returns the process id, or the error.
struct LaunchResult {
    unsigned long processId = 0;
    std::optional<WinError> error;
};
[[nodiscard]] LaunchResult launchEditor(const std::wstring& program, const std::wstring& file);

}  // namespace st::platform::win
