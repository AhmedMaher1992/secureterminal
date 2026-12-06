# Terminal search

Use **Edit → Find in Terminal** or Ctrl+F to open the find bar. Enter searches forward; Shift+Enter searches backward. The arrows repeat the corresponding search, Escape closes the bar and returns focus to the terminal. Search can be case sensitive, whole word, limited to the currently visible screen, or applied to retained scrollback. Matches are highlighted and the view scrolls to the current result.

Search reads terminal cells through `TerminalSearchProvider`; it does not copy a rendered image or materialize the entire scrollback. The UI advances in batches of 256 lines on timer turns. Matching respects stored cell text, ANSI styling, wide-cell continuations, and soft wrapped rows. Unicode matching is limited by the terminal engine's existing Unicode model: full grapheme segmentation, bidi reordering, and Arabic shaping are not implemented. Search is bounded to the retained history at the time the scan begins; restart the query to include later output.

Measured in Phase 8b (Release, `bench_productivity`, see [testing.md](testing.md)): a full scan of 1,000,000 retained
lines takes 1.15-1.28 s depending on the options, with no single 256-line batch above 1.4 ms; through the find bar a match
on the last of 1,000,000 lines is highlighted after 1.45 s while the GUI event loop never stalls for more than 3.2 ms.
Before Phase 8b the same scan cost about 10 us per line (1027 ms per 100,000 lines) because every cell allocated
temporary strings; ASCII cells now take an allocation-free path. Run `test_terminal_search` for the correctness checks.
