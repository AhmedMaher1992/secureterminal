# The user interface on a real display (Phase 12)

Until rc1 every UI suite ran on Qt's `offscreen` platform only. Phase 12 adds three ways to look at the application on
the Windows platform. All are test tools; nothing here ships.

## UI suites on the Windows platform

The platform of every UI suite comes from one CMake cache variable:

```bat
cmake --preset default -DST_UI_TEST_QPA=windows
ctest --preset debug -R "<suites>"
cmake --preset default -DST_UI_TEST_QPA=offscreen
```

Windows open on the desktop while the suites run. Two things only show there:

* CTest starts each test through `cmake -P tests/run_test.cmake`, and Qt applies the launcher's hidden show state to the
  first window a process shows, so that window was never exposed (measured with a probe: 30 s, later windows 25 ms).
  `tests/unit/first_show.cpp`, linked into every test, spends that first show on a 1x1 window.
* Text measures differ between platforms: the offscreen platform's fonts are about twice as wide as the Windows fonts
  (Quick Connect: 982 against 480 device-independent pixels). Sizes are therefore only checked on the Windows platform.

## Dialog checks (`test_dialog_checks`, `test_dialog_checks_150`)

`tests/gallery/Catalog.*` lists every dialog, dock and bar and opens each the way the application does: a `MainWindow`
with a session database in a temporary `SECURETERMINAL_HOME` (credentials in memory, never in the Windows Credential
Manager), its menu actions, and real connections to local test peers (the asyncssh server for SSH and SFTP, scripted TCP
peers for Telnet and raw TCP). Modal dialogs are caught while their `exec()` runs. For every dialog the test checks:

* its minimum size fits a 1366x768 screen (48-pixel taskbar, title bar and borders) at 100 % (`test_dialog_checks`) and
  150 % (`test_dialog_checks_150`, `ST_DIALOG_SCALE=1.5`), and as opened it fits the screen it is on (Windows platform
  only; dialogs larger than their screen are shrunk when shown, `ui/DialogRules`);
* no letter is the mnemonic of two visible controls (on every page of a tab widget);
* Tab reaches every visible, enabled control in reading order (radio groups by one member, as on Windows; a view counts
  as reached when focus lands in its cell widget), and every reached control has an accessible name;
* Esc closes it (a question that Esc raises is reported).

## Screenshot gallery (`st_gallery`, `tools/gallery.ps1`)

```powershell
powershell -ExecutionPolicy Bypass -File tools\gallery.ps1 -Out build\p12\gallery
```

Runs the catalogue at 100, 150 and 200 % (`QT_SCALE_FACTOR` = target / the monitor's own scale) in light and dark
(`QStyleHints::setColorScheme`; the Windows setting is not changed) and saves a PNG of every entry and every tab page,
an `index.txt` per run and one contact sheet per entry. The findings of Phase 12 and what was changed are in the Phase 12
report.

Phase 15: each visited window is also searched for small marks a person has to find (the float and close buttons of
docks, the menu arrow of tool buttons, widgets with the property `stMark`). Their contrast is measured in the pixels that
were really painted (`tests/gallery/Contrast.h`) and written to `index.txt`; less than 3:1 is a problem of the run. The
platform style painted these marks at 1.26 to 1.42:1 in the dark scheme; `ui/AppStyle` draws them in the palette's text
colour instead (10.6:1 and more in both schemes).

Phase 13: the UI Automation walk of the same windows (names, roles, focus, the terminal's text) is described in [accessibility.md](accessibility.md).
