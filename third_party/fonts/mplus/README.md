# M+ BITMAP FONTS, 10 dot Japanese (`mplus_j10r.txt`)

The Japanese glyphs (kana, punctuation, JIS level 1 and 2 kanji) for the port's own menus, used when the Japanese disc's font isn't there (user decision 2026-12-10: the bundled open font for players without a Japanese disc, the disc's own font when a Japanese disc is present).

- Source: M+ BITMAP FONTS by COZ, `mplus_j10r` (via Debian/Ubuntu `xfonts-mplus` 2.2.4).
- Licence: free, unlimited permission to use, copy and distribute, modified or not ([LICENSE](LICENSE)).
- Regenerate with `python -I tools/make_cjk_font.py` (needs `pip install pcffont`). Embedded into the exe at build time (`ps1recomp/ps1Runtime/CMakeLists.txt`).
