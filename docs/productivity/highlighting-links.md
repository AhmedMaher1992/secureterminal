# Keyword highlighting and links (Phase 9)

## Keyword highlighting

Rules belong to a terminal profile (Profiles dialog, "Highlighting & links"; schema v9, at most 64). A rule is a literal
or a regular expression (PCRE2 through `QRegularExpression`), case-sensitive or not, with a foreground colour and
optional bold and underline. Later rules win where rules overlap.

* Applied at render time to the rows being painted only (`Highlighter`, a `RowDecorator` of the renderer): the engine's
  cells are never changed, history is not scanned, and selection/search colours still take precedence.
* Rules are data. They can change how text looks and nothing else: no commands, no sounds, no input.
* A regular expression is rejected when it does not compile, matches empty text, or takes more than 1 ms on any row of an
  adversarial 200-column sample (`sessions::checkPattern`). `(a+)+$` takes ~260 ms on that sample (Debug) and is refused;
  an IPv4 pattern takes ~12 us.
* At run time, a rule that spends more than 8 ms in one repaint is switched off for that terminal and a note says so.

Measured cost (`bench_terminal --only=H`, Release, full 200x60 repaint of log-like text, 2026-12-07):

| Rules | Full repaint | Added by highlighting |
|---|---|---|
| 0 | 3.39 ms | - |
| 10 | 4.82 ms | +1.42 ms |
| 50 | 6.17 ms | +2.77 ms |

Target written into the benchmark before measuring: at most +16 ms with 50 rules. Met.

## Links

* Detected: `http`/`https` URLs in the visible text (trailing sentence punctuation and an unbalanced `)` are trimmed),
  and OSC 8 hyperlinks (`ESC ] 8 ; params ; URI ST`). The engine records OSC 8 targets in a table of at most 4096
  distinct printable-ASCII URIs of up to 2048 bytes; the cell keeps a 16-bit link id in its formerly reserved field.
  Since Phase 10 scrollback history keeps OSC 8 link ids (2 bytes per linked line plus 4 per link start or end; measured
  97.1 bytes per 80-column line without links, 107.6 with one link); the table survives a reset and reclaims ids that
  nothing refers to any more when it is full (a reclaim that frees nothing is not repeated for 1000 history lines).
* Ctrl+hover underlines the link and shows the full target as a tooltip; Ctrl+click asks "Open this address in your
  browser?" with the **full target** and opens it only after the user confirms. A click without Ctrl, or with Ctrl
  elsewhere, behaves as before (selection, mouse reporting).
* Only `http` and `https` targets with a host are offered; `file:`, `javascript:`, `ssh:`, `ftp:` and anything else are
  never underlined or opened, whatever an OSC 8 sequence says.
* Off-switch per profile ("Links"), on by default.

## Security review: links

| Threat | Mitigation | Residual risk |
|---|---|---|
| Misleading link text (OSC 8 shows "bank.example", targets elsewhere) | The confirmation always shows the full target; nothing opens without Ctrl+click and a confirmation | A user can still confirm a malicious http(s) URL |
| Dangerous schemes (file, javascript, custom protocol handlers) | Only http/https with a host are accepted, at detection and again at activation | - |
| Memory exhaustion through many OSC 8 targets | 4096 distinct targets, 2048 bytes each; unreferenced ids reclaimed when full | Up to ~8 MB of targets per terminal in the worst case |
| An old line in history pointing at a newer target after its id was reused | The table is not cleared on reset; an id is reused only after a scan of both screens and history found no reference to it | - |
| Programs opening links by themselves | No escape sequence opens anything; opening needs the user's click and confirmation | - |

## Tests

`test_highlight`: literal/regex/case rules, overlap order, wide characters, disabled rules, the runtime guard, pattern
validation and rendered pixel colours; URL detection, OSC 8 recording/bounds/reset in the engine, hover underline,
Ctrl+click confirmation (declined and accepted), non-http targets, plain clicks and the off-switch. `test_profiles_ui`
round-trips rules and the switch through the dialog and refuses a slow rule.
