# Japanese and European releases, and translating the port's own text

Design only. Two separate goals:

- **A.** Run the Japanese and European discs, not only the USA disc (SLUS-01040).
- **B.** Translate the port's **own** text (First Boot, Settings, debug menu, on-screen messages, disc-check reports, the planned DISC-folder readme) into Japanese, English, French, Italian, German and Spanish.

The game's own text is out of scope here. Fan translations of the game itself are a separate ROADMAP item ("Text dumper/rebuilder").

Claims marked **[unverified]** still need checking against a real disc or a primary source. No JP or EU image is available yet (2026-12-07).

## 1. Releases

| Release | Serial (SYSTEM.CNF) | Game language | Notes |
|---|---|---|---|
| USA | SLUS-01040 | English | Supported today. The Greatest Hits reprint has the same serial and the same redump hash. |
| Japan | SLPS-02377 | Japanese | 2000-02-10. Redump lists one hash shared by the PSone Books (SLPS-91457), Ultimate Hits (SLPM-87393) and Asia (SCPS-45486) editions. Our dumps table records this as `other_serials`. |
| Europe | SLES-02754 | English | 2000-06. PAL. LibCrypt. |
| France | SLES-02755 | French | PAL. LibCrypt. |
| Germany | SLES-02756 | German | PAL. LibCrypt. psxdatacenter: "Menus and gameplay are in German". |
| (?) | SLPS-02804 | ? | Listed as "CH" on Data Crystal with no explanation **[unverified]**: possibly a Chinese-market or trial disc. Ignore until someone has one. |

- **One language per disc.** No EU disc has a language selector, and there was no official Italian or Spanish release. Data Crystal lists Italian and Spanish versions only as fan translations.
  - So the "language of the disc" is a property of the serial, not a menu choice.
- **Disc size.** All five redump entries are one data track of 319,151 sectors. The redump hashes are in `configs/vagrant_story_dumps.toml`.
- **Demos.** Trial discs exist (JP Taikenban; US demo on Square sampler discs) **[unverified]**. They are out of scope.
- **Sources:**
  - redump.org discs 164 (USA), 9978 (EU), 12636 (FR), 548 (DE) and 1639 (JP), retrieved 2026-12-06 into the dumps table. redump.org refused connections on 2026-12-07, so these were not re-checked.
  - [Data Crystal: Vagrant Story](https://datacrystal.tcrf.net/wiki/Vagrant_Story).
  - [psxdatacenter SLES-02756](https://psxdatacenter.com/games/P/V/SLES-02756.html).
  - docs/port-maps/VagrantStory-Port.md. VSP was developed on the PAL disc, recognises SLPS_023.77, and documents LibCrypt.

**Support order:**

1. **EU English (SLES-02754).** Its code is most likely closest to the USA build, since both are English localisations. It also forces the PAL and LibCrypt work that FR and DE need.
2. **FR and DE.** These are probably the same code as EU with different text and data sizes **[unverified]**.
3. **JP.** It is the earliest build and probably has the most code differences, and it has a different text system (§5).

The user can reorder this if JP matters more (question Q1).

## 2. Detection and release profiles

What exists today:

- `disc_verify.cpp` already parses the BOOT line of SYSTEM.CNF (`serialFromBootPath`), matches the serial against `[[dump]]` entries including `other_serials`, and verifies hashes.
- `exe_extractor.cpp` finds the boot EXE the same way.
- What is missing is everything after "which release is this?".

Proposal: a **release profile**, chosen once at start-up from the serial, before any guest code runs.

- `configs/vagrant_story.toml` keeps the game-wide keys. It gains a `[release.<id>]` table per release, holding:
  - `serials`
  - `video = "ntsc" | "pal"`
  - `language` (`en`/`ja`/`fr`/`de`)
  - `libcrypt`
  - `exe` (SLUS_010.40 / SLES_027.54 / SLES_027.55 / SLES_027.56 / SLPS_023.77)
  - `addresses` (path to that release's address table, §4)
  - the per-release overrides of the address-bearing tables: `[load_turbo]`, `[input]`, `[prompt_icons]`, `[debug.cheats]`, `[timing].gpu_env_addr`
- Release ids: `us`, `eu`, `fr`, `de`, `jp`.
- **Unknown serial.** If the serial is unknown, or is known but has no compiled image, First Boot says so ("this build has no code for SLES-02755; run regen with that disc") and stops. This matches the existing "game files first, hard stop" rule.
- **Several discs.** Only one disc is active at a time. If ISO/ holds several images, First Boot and Settings > System list the verified ones. The choice is saved in settings.toml (`[disc] image`).
- **Memory cards.** Save file names carry the serial: `vs_chest.cpp` hard-codes `"BASLUS-01040VAG<n>"`. EU saves are `BESLES-0275x…` and JP saves are `BISLPS-02377…`.
  - Saves are not compatible between releases, because the save layout may differ **[unverified]**.
  - Keep one `memcards/<release>/` folder per release so they never mix.
  - Build the name prefix from the profile.

## 3. Recompiling each release (historical: the recompiler is archived at tag `archive/recompiler-2026-12-08`; the interpreter needs only per-release metadata, so most of this section no longer applies)

What is release-specific now:

- `tools/regen.py` hard-codes `ISO/Vagrant Story (USA).bin`, `extracted/` and `generated/vagrant_story_*`.
- `tools/vsmap.py` hard-codes `BOOT_EXE = "SLUS_010.40"`.
- `gen_overlays.py` takes code ranges from rood-reverse's splat config. That config is **USA-only**: `external/rood-reverse/config/` has just `SLUS_010.40` and the US overlay folders.
- Generated metadata (`vagrant_story_recomp.toml`: 4,193 distinct addresses; `vagrant_story_overlays.toml`: 2,253) is entirely address-keyed, so every line of it is release-specific.

**Option 1: one exe per release.** Rejected:

- The user would juggle several exes.
- The settings, launcher and First Boot would have to be shared by an outside launcher.

**Option 2: one exe holding every image the user has supplied.** Chosen:

- **Namespacing.** Each release's translation goes into its own generated file, `generated/<rel>/recompiled_out.cpp` (31.5 MB of C++ for USA today), with symbols prefixed `us_func_…`, `jp_overlay_TITLE__…`.
- **Shared runtime.** Each image also gets its own dispatch tables: `recomp_lookup`, `recomp_overlay_lookup` and the jump tables. The runtime holds a pointer to the active table set, chosen by the profile.
  - This touches the recompiler's emitter, which emits global names today, and the generated lookup functions.
- **Only discs the user owns get compiled.**
  - The exe is always built on the user's machine from their own disc (README; the recompiled C++ is never shipped).
  - `regen.py` loops over every verified image in ISO/ and builds one exe containing each release found.
  - A user with only the USA disc gets today's binary.
- **Cost:**
  - **Size.** The exe is 18.7 MB today, most of it the translated code. Each further release adds roughly 12–15 MB **[estimate]**, so about 80 MB for all five. That is acceptable.
  - **Build time.** Roughly linear in the number of releases. The generated files build in parallel, but `recompiled_out.cpp` is one huge translation unit per release, so splitting it into chunks would help (it already would for USA).
- **Generalising the tools.**
  - `regen.py --release <id>|all`.
  - Extract to `extracted/<rel>/` and generate into `generated/<rel>/`.
  - `vsmap.py` takes a release and reads the boot EXE name from SYSTEM.CNF.
  - `find_overlay_base.py` reruns per release. The slot table at 0x80010000 is probably identical, but this must be confirmed per release.
  - `gen_overlays.py` has no splat config for non-US releases. It falls back to its own `jal`-target and prologue discovery, seeded with functions mapped from USA (§4).
  - The `configs/*.txt` inputs (extra_functions, local_jumps, overlay_functions, patches, idle_loops, pump_only, hle_*) become per-release: either `configs/<rel>/…` or entries tagged with a release.
  - **Tracked metadata.** Only `generated/<rel>/*.toml` is tracked, as today. These are addresses only, so they stay within the game-data policy.

## 4. Hard-coded USA addresses and hooks

Inventory taken 2026-12-07. Counts are distinct `0x80xxxxxx` literals, counted with a small read-only regex scan.

**Recompiler inputs** (configs/):

| File | Count | Features |
|---|---|---|
| entry_hooks.txt | 28 active hooks + 5 commented diagnostics | BOOT 2 (pad init, pad read); BATTLE 4 (effect tick, chest debug, openMenu, forest minimap); TITLE 7 (save list ×6, title menu); MENU7 7 (chest, save list ×5, packageGameSaveData); MENU5 3 (forest map); MENUD 2 (chest limits); MAINMENU 2 (chest rows, list paging); MENUE 1 (manual icons) |
| patches.txt | 4 guarded words | skipintro (TITLE logo counter), saveanywhere ×3 |
| extra_functions / local_jumps / overlay_functions / hle_disable / hle_enable / idle_loops / pump_only / overlays | 8 / 8 / 12 / 8 / 2 / 2 / 3 / 2 | recompiler control-flow fixes, v_wait idle loop, HLE choices |
| vagrant_story.toml | 12 | load turbo (busy word, disk state, BATTLE code words, transition gate, sound tick), first-person flag, cheat pointer, ResetGraph env block |
| regress.toml | 10 | checkpoint conditions (menu state, zone) |

**Runtime C++:** 178 distinct addresses.

| File | Count | Feature |
|---|---|---|
| vs_chest.cpp | 48 | instant chest, modern limits, sidecar; includes MENU7's "Container" string and BATTLE text/box functions it calls |
| vs_savelist.cpp | 34 | 50-slot save list (MENU7 and TITLE copies of each function, element arrays) |
| vs_actions.cpp | 15 | debug Fill inventory / Max level (item tables, zone context) |
| vs_listpage.cpp | 15 | L2/R2 paging |
| vs_forestmap.cpp | 13 | Snowfly Forest labels (calls `vs_battle_renderTextRaw`) |
| vs_warp.cpp | 12 | debug warp |
| vs_confirm.cpp | 9 | confirm/cancel swap, map shortcut, manual icons |
| vs_title.cpp | 4 | Settings from the title screen |
| psyq_diag.cpp | 18 | effect/room diagnostics |
| main_host.cpp | ~10 VS-specific | status line, warp (most of its 44 literals belong to other games or are generic) |

The `[prompt_icons]` VRAM rectangles and CRCs are also per release. They are not RAM addresses, but the JP and PAL font pages may sit elsewhere or hold different art.

**Per-release address table.**

- Move every literal above behind a name. Add `configs/<rel>/addresses.toml`, a flat table of `name = 0x…` keyed by rood-reverse symbol names where one exists (`vs_battle_renderTextRaw`, `zoneContext`, `vs_menu7_saveContainerMenu`, …).
- The C++ gets an `addr::get("zoneContext")` lookup, resolved once into a struct at start-up. `entry_hooks.txt` and `patches.txt` name symbols instead of addresses, and regen resolves each one through the release's table.
- **Strict loading.** A missing name disables the feature that needs it, with a log line and the Settings entry greyed out: "not available on this release yet". It never falls back to a USA address.
- Guarded patches already fail the build on a wrong word. Entry hooks also gain an expected-first-word check per release.

**Finding the counterparts:**

1. **Function matching** (new read-only tool, `tools/port_addresses.py`).
   - Fingerprint every USA function from the generated boundaries: instruction words with these fields masked out:
     - `jal` targets
     - `lui`/`addiu`/`ori` immediates and the immediate offsets of loads and stores that pair with a `lui`
     - `$gp` offsets
   - Find unique matches in the other release's EXE and overlays, at the same overlay base.
   - Spread matches through the call graph: when a matched caller's N-th `jal` goes to function X in USA, it goes to X's counterpart.
   - Recover data addresses from the matched instructions' `lui`/`addiu` pairs at identical instruction offsets.
   - Output: a proposed `addresses.toml` with a confidence for each entry (unique / propagated / ambiguous).
   - **Never store the fingerprints.** They are derived from game code, so they are computed on the fly from both local discs (game-data rule).
2. **Symbols.** rood-reverse covers only USA, so `tools/symbols/` stays USA-only. Other releases get names by mapping through step 1.
   - The PsyQ library signatures (`ps1Analyzer/data/psyq_signatures.toml`) are not region-specific and match directly.
3. **`mips-analyst`.** Use it only for what step 1 leaves ambiguous or unmatched, one function per question, as the loop rules require.
4. **Verify by running.** Each feature gets a regress checkpoint per release (§7).

**Expected difficulty:**

| Risk | Features |
|---|---|
| Low (logic only, matched by code) | IRQ/libetc, CD queue, load turbo, pad hooks, confirm swap, list paging, title Settings hook, idle loops |
| Medium (data layout may differ) | debug actions/warp (item tables and zone ids should be the same; string tables differ), cheats (actor stats layout), memory-card naming |
| High (text-layout dependent) | **save list**: rewrites the header "MEMORY CARD slot 1" by matching the glyph codes of "slot " (`kSlot` in vs_savelist.cpp) and writes digit glyphs with 0x8F as space and 0xFF as the end marker. **Chest**: the "Container" string address and the `count/capacity` widths. **Forest map labels**: `textWidth` and `renderTextRaw` of the US small font. **Manual page icons**. **Prompt icons** (font page). All are English-text specific; FR/DE strings are longer, and JP uses another encoding (§5). |
| High (PAL platform) | **LibCrypt** (all three PAL discs) and **50 Hz timing** |

**PAL platform work** (needed before any EU disc runs):

- **LibCrypt.**
  - The disc check in `disc_verify.cpp` currently warns that LibCrypt isn't supported.
  - The image readers can already read subchannel data (`readSubchannel`), and `.sbi`/`.sub` sidecars are detected, but the CD controller doesn't use them.
  - Implement `.sbi` loading and GetlocP Q replacement as VSP does, keeping the last valid Q when a sector's Q is altered.
  - Preserve COP0 $3/$5/$9 across our interrupt entry: VSP found LibCrypt keeps its state in the debug registers.
  - Without this the game hangs at NOW LOADING (VSP).
  - Never patch the check out on the user's disc image.
- **50 Hz.** `gpu.cpp` decodes the GP1(08h) PAL bit, but VBlank pacing is NTSC-only.
  - Add PAL VBlank timing: 677,376 cycles per frame at 50 Hz, versus 564,480 for NTSC (VSP).
  - Display: the PAL picture height and offsets **[unverified for VS]**.
  - Offer a "PAL at 60 Hz" option (VSP's `--pal60`), which runs PAL logic on the NTSC period.
  - The 60 fps and widescreen work must take the frame period from the profile, not assume NTSC.

## 5. Game text and fonts by release

- **USA and EU English.** One-byte glyph codes in the game's own table, not ASCII:
  - letters start at 0x0A after the digits
  - 0x8F is a space
  - 0xFF ends a menu string
  - see the `kSlot` bytes and Data Crystal's Vagrant_Story/TBL
  - `vs_battle_renderTextRaw` (used by the forest labels) takes a different, raw form.
- **FR and DE.** Same scheme **[unverified]**, with accented letters added to the table and font. The glyph codes of letters may shift, so any hook that matches or writes glyph codes needs a per-release code table.
  - German strings run about 30% longer, so a chest `count/capacity` or a relabelled header can overflow fixed boxes.
- **JP.** Kana and kanji are drawn from a separate glyph set, probably with multi-byte codes (an escape byte plus a page or index) and a different font page in VRAM **[unverified; check the JP TBL and VRAM on a real disc]**.
  - Consequences:
    - (a) The save-list header rewrite must match Japanese glyph codes, or be redesigned to rebuild the header from a template per release.
    - (b) Forest labels use Latin letters (A–Z and "?"), which the JP font has in full-width form **[unverified]**. Map them through a per-release code table.
    - (c) `textWidth` changes.
    - (d) Prompt icons: the JP game swaps Circle and Cross confirm/cancel (Japanese convention) **[unverified for VS]**. The confirm/cancel swap's "Modern"/"Original" labels and defaults must follow the release.
- **Rule for all hooks that read or draw game text.** They go through a per-release `GameText` helper (encode, decode, measure, terminator, space) built from that release's table. Hooks never embed byte strings.

## 6. Translating the port's own text

**Scope.** Today it is all hard-coded English literals:

| Where | Lines with literals | What it is |
|---|---|---|
| `ps1Runtime/src/ui/first_boot.cpp` | 61 | First Boot |
| `ps1Runtime/src/ui/settings_menu.cpp` | 66 | Settings |
| `ps1Runtime/src/ui/debug_menu.cpp` | 21 | debug menu |
| `ui/menu.cpp`, `settings.cpp` | a few | |

Plus the user-facing messages in `cdrom/disc_verify.cpp`, the on-screen OSD (`gpu/osd.cpp`), the First Boot still captions, and the planned DISC-folder readme (ROADMAP: First Boot asks for game files first).

- Estimated 250–350 strings **[estimate]**.
- Log lines (`fmt::print`) and `[debug.cheats] about` stay English.

**String tables.**

- Store them in `assets/lang/<code>.toml` (codes `en ja fr it de es`). The flat keys are the English source text's stable ids, for example `settings.video.scaling = "Scaling"`.
- Use `{}` placeholders in fmt style, with named fields where word order changes (`{count}`).
- Plurals: `_one` / `_other` suffixes are enough for these six languages.
- `en.toml` is the source. A build-time check fails when a key used in code is missing from `en` and warns when it is missing from another language; a missing key falls back to English.
- These are original text, so they are fine to commit (they are not game data). Add a provenance line per file in `assets/MANIFEST.toml`: "machine translation by Claude, native review: pending/<name>".
- Code calls `tr("settings.video.scaling")`. A small extraction script lists literals that don't go through `tr`.

**Choosing the language.**

- **Default:** the disc's language from the release profile (JP → ja, FR → fr, DE → de, US/EU → en).
- **Override:** Settings > System > "Language" (shown in its own language: 日本語, English, Français, Italiano, Deutsch, Español), saved as `[ui] language` in settings.toml.
- **First Boot runs before any disc is known.** Its first page, "game files", is shown in the OS UI language (`GetUserDefaultUILanguage`), falling back to English, with a language picker on that page. Once a disc is verified, the disc's language becomes the default unless the user picked one.

**Fonts.** Host UI draws on the 320×240 canvas.

- **Latin.** `menu.cpp` uses a hand-authored proportional 7+2 px font with ASCII only, so FR/IT/DE/ES need about 40 extra glyphs:
  - À Â Ä Ç É È Ê Ë Î Ï Ì Ñ Ò Ó Ô Ö Œ Ù Ú Û Ü ß
  - the lower-case forms
  - ¿ ¡ « » ' € and the like
  - Hand-author them in the same style. Capitals with accents need two rows above the cap height, so the line height grows from 9 to 11 px.
  - Keeps the "native resolution" rule.
- **Japanese.** It cannot be hand-drawn at scale (about 2,000+ kanji in use). Candidates, all bitmap fonts at native size:

  | Font | Size | Licence | Coverage | Fit |
  |---|---|---|---|---|
  | Ark Pixel (TakWolf) | 10/12 px | SIL OFL 1.1 (font); build tools MIT | Latin, kana, Jōyō kanji | **First choice**: 12 px fits 18–19 lines on 240; OFL may be bundled with GPL software |
  | Fusion Pixel (TakWolf) | 8/10/12 px | SIL OFL 1.1 | pan-CJK + Latin | fallback for missing kanji |
  | k8x12 / misaki (Little Limit) | 8×12 / 8×8 | free software, redistributable **[exact text unverified: the site points to its font.htm licence page]** | JIS X 0208 levels 1+2 | misaki 8 px is very cramped for UI |
  | Shinonome (東雲) | 12/14/16 px | public domain **[unverified]** | JIS X 0208 + ISO-8859-1 | older style |
  | PixelMplus | 10/12 px | M+ FONT LICENSE **[unverified]** | JIS X 0208 | 12 px only legible |

  - Ship only a subset baked at build time: the glyphs the `ja.toml` strings use, plus kana and ASCII. It goes into `assets/fonts/` with the OFL text and a MANIFEST entry.
  - Check the licence file when vendoring.
- **Glyphs from the user's disc** (optional, later). Build the host font from the game's own font page into `game_assets/` at run time, as the prompt icons do, for an exact VS look.
  - Only for glyphs the disc has: the US disc has no ñ or ¿ **[unverified]**, and the JP disc has a limited kanji set.
  - So the shipped fonts stay as the fallback per glyph.

**Layout and overflow.**

- Measure each string at render time. Menus already lay out proportionally.
- When a label plus its value is wider than the row:
  1. shrink the gap
  2. use the `<key>.short` variant if the table has one
  3. wrap the help text, never the labels
  4. elide with "…" and log it as an overflow.
- A test renders every Settings and First Boot page in every language headlessly. It fails on any elided label and writes PNGs to runs/ for review.
- Japanese never breaks lines at spaces: wrap by character, with the usual kinsoku rules (no 。、」 at line start).

**Workflow.**

1. Extract the English keys.
2. Claude translates into five languages, keeping each string's length within about 1.3× the English and following existing VS terminology from the matching official release (French and German disc terms for "Risk", "Break Arts" and so on, taken from the user's own disc and **never committed**; JP terms likewise).
3. Every non-English file starts as `review = "machine"`. Settings shows "(machine translation)" next to the language until a native reviewer flips it to `review = "native"`.
4. Screenshot check: the render test's filmstrip, one PNG per page and language, gets looked at before merging.

## 7. Increments

Each increment lists what it must deliver ("Done when").

1. **Release profiles and detection.**
   - `[release.*]` exists in the config.
   - The profile is chosen from SYSTEM.CNF.
   - First Boot reports "known release, no code for it" for SLES/SLPS images.
   - Per-release memcard folders and save-name prefix.
   - USA regress stays 45/45.
2. **Address table refactor (USA only).**
   - All 178 runtime literals, the 28 hooks and the 4 patches go through named entries in `configs/us/addresses.toml`.
   - Missing names grey out their feature.
   - No behaviour change; regress 45/45.
3. **Multi-image recompiler.**
   - Per-release prefixes and lookup tables.
   - `regen.py --release`.
   - The exe holds USA plus a dummy second copy of USA under another prefix, and runs either one by profile. Regress passes on both.
4. **Host string tables (English only).**
   - `tr()` and `en.toml` are in place, the literal scanner is clean, and output is unchanged.
   - **EFIGS done (2026-12-08):** `fr it de es` in `assets/lang/` (`review = "machine"`), embedded at build; `strings::setLanguage`. The language is `PS1_LANG`, else settings.toml `[ui] language`, else the disc's (`release::languageOf`), else English; `auto` follows the disc. Settings > System > Language added 2026-12-10 ("Automatic: <disc language>" first; the help notes an unreviewed machine translation, instead of a tag beside the name). Japanese is still to do.
   - `osd.*` and `chest.*` are drawn with the game's / banner upper-case fonts, which have no accents: those translations are plain ASCII (German AE/OE/UE). `tools/check_strings.py` enforces it, and that each language has every id and placeholder.
5. **Fonts.**
   - Accented Latin added to the hand font (done: `menu.cpp` composes the accents from the plain glyphs; UTF-8 decoded).
   - Ark Pixel 12 px subset baked in, with the licence and MANIFEST entries.
   - The render test shows sample strings in all six languages.
6. **Translations.**
   - `ja fr it de es` drafted (review = machine).
   - Language setting and defaults work.
   - Filmstrip reviewed, with no overflow.
   - Done when every page renders in every language without elision.
7. *(needs EU disc)* **PAL platform.**
   - SBI/LibCrypt and 50 Hz timing.
   - Done when EU English boots to the title screen and gets past NOW LOADING into the first room, verified by screenshots.
8. *(needs EU disc)* **EU English counterparts.**
   - `port_addresses.py` produces `configs/eu/addresses.toml`, with ambiguous entries resolved through mips-analyst.
   - The EU regress subset passes: boot, title, New Game, first room, save/load, menus.
   - Low and medium risk features run.
9. *(needs FR/DE discs)* **FR, DE.**
   - Same as 8, plus a `GameText` code table for each.
   - Save list, chest and forest labels checked on screen in French and German.
10. *(needs JP disc)* **JP.**
    - Same as 8, plus the JP `GameText` and a save-list header redesign.
    - Checks: the confirm/cancel convention, prompt icon slots on the JP font page, and all features on screen.
11. **Glyphs from the disc** (optional): the host font is drawn from the user's disc where it covers the glyphs.

Items 1–6 need no new discs and can start now.

## Questions for the user

1. **Order:** EU English → FR/DE → JP, or JP first?
2. **One exe with every release you've supplied, or one release at a time?**
   - One exe with every release: about 80 MB with all five, and builds take longer.
   - One release at a time: you'd switch with regen.
3. **Japanese release:** should the port follow its button convention (Circle confirms), or always use the global Confirm/Cancel setting?
4. **Fonts for Japanese:**
   - Is a bundled OFL pixel font (Ark Pixel 12 px) acceptable?
   - Or must host text in Japanese also look like the game's own font, which would mean drawing it from the disc?
5. **Native reviewers:** do you have any for ja/fr/it/de/es? Until then, should machine translations be shown with a "(machine translation)" tag, or hidden?
6. **Debug menu:** translate it too, or keep it English as a developer tool?

## 8. Status (2026-12-10)

- **PAL discs:** LibCrypt is emulated (`docs/notes/libcrypt.md`). EU, FR and DE
  go from the title through NOW LOADING into the opening scene (screenshots:
  the opening dialogue in English, French and German).
- **JP disc:** New Game plays the opening. Its text font is
  `BATTLE/SYSTEM.DAT` section 7: 12x11 glyphs, two 2-bit planes per 4-bit
  texel, 21 per row; code = (block << 9) | cell, block = page * 2 + plane,
  pages uploaded at VRAM (832,0), (896,0) and (960,66), so blocks 4-5 start at
  cell 126. `MENU/FONT14.BIN` is the same glyphs at 14x14 (name entry only).
  Strings: a byte below 0xE5 is a code; 0xEC-0xF7 + n gives ((b - 0xEC) << 8) | n;
  0xE7 ends a string; 0xF8-0xFF take one argument. The glyph order is the
  game's own (kana in its own order, kanji roughly by stroke count), with no
  JIS table on the disc, so `configs/jp_text_codes.txt` (2,011 codes, read by
  hand off contact sheets; `tools/make_jp_font_map.py` draws them) names each
  glyph. With a JP disc the port's menus draw kana and kanji from the disc's
  font (`runtime/ui/jp_disc_font.h`), the bundled M+ font for the rest.
- **PAL 50 Hz (2026-12-10):** Settings > Motion > PAL 50 Hz, only with a PAL
  disc, off by default (60 Hz). What PAL60 changes: `docs/notes/pal-timing.md`.
- **Save and reload (2026-12-10):** `tools/regress.py --disc IMAGE` runs the
  checkpoints on another disc, with its own fixtures under
  `game_assets/test_fixtures/<image>/`. The scripts' USA RAM markers (menu
  state, control mode, submenu cursor, zone, arts) move to the release's
  addresses at run time (`ps1::release::scriptAddr`). save-overwrite,
  save-overwrite-reload and save-slot2 pass on EU, FR, DE and JP. JP save files
  are named `BISLPSP02377VAG1..5`.
- **LibCrypt check timing:** the check asks GetlocP at each sector's INT1 and
  never fetches the data; the drive's overrun hold made that ~8 s (host time).
  A GetlocP while the sector waits now ends the hold: ~0.3 s.
- **Feature address groups:** `[groups.<feature>]` in
  `configs/release_addresses.toml` ports a feature's USA addresses in bulk;
  the runtime reads them with `ps1::release::at(module, usa)`.
- **Storage chest and list paging (2026-12-10):** run on EU, FR, DE and JP (`[groups.chest]`;
  chest-* checkpoints pass on EU and JP). If any address a chest hook needs does not port,
  every chest hook does nothing on that release. Card files are `BE<serial>VAG<n>` on
  PAL discs and `BISLPSP02377VAG<n>` on JP. The 50-slot list and the forest/warp/
  action/widescreen per-frame hooks stay base-release only. The chest draws its own
  labels in the small raw (ASCII) font, which looks right on JP; the only game-encoded
  string it uses is the disc's own "Container" text. `[manual.<serial>]` in
  release_addresses.toml holds addresses checked by hand (JP packageGameSaveData,
  which differs from USA only in register allocation).
- **Extras on every release (2026-12-11):** chest, 50-slot save list, forest
  map (off on JP: its labels need Latin glyphs), warp, debug actions and cheats,
  map shortcut, 4:3 cutscenes, rumble, the title's Settings entry and the
  COMMAND menu's Settings row (SETTINGS / RÉGLAGES / EINSTELLUNGEN / 設定) all
  resolve their addresses per release and stay off where one didn't port.
- **Full regress (2026-12-11, -j 4):** USA 86/86, EU 82/86, FR 79/86,
  DE 77/86, JP 72/86. What still fails, and why:
  - every disc: perf-field, perf-fight (real-time runs that load from the card
    too slowly under -j 4; not yet checked alone), quick-manual-icons-modern
    (the swap is keyed to the USA manual's line numbers; left USA-only).
  - PAL: shp-wep-field (the checkpoint expects the USA model's hash).
  - FR, DE: warp-snowfly and debug-menu-warp (the warp's room name in the log
    is the disc's language); controls-clear (its log lines are translated);
    DE report-replay (not looked at).
  - JP: the forest-map checkpoints (feature off), warp-snowfly /
    debug-menu-warp (as FR/DE), past-the-wyvern, past-the-dragon and
    credits-pages-16x9 (expect USA disc LBAs), l2-shortcut-panel (USA font
    page), map-field-no-trails and controls-clear (not looked at).
- **Not yet:** the PAL60 timer patches (`docs/notes/pal-timing.md`), and the
  test expectations above that are tied to the USA disc or English text.
